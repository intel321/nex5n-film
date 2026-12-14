# The key probe (offline, firmware 1.00)

`libnex5nkeyprobe.so` is preloaded into `im.elf`, next to the hook or on its own. It answers two
questions for the film shelf: **which function sees every key press, and which screen is up?**
It wraps twelve functions in `libObj.so`. Each wrapper calls the real function with the same
arguments and returns its result. It only logs.

| File | What |
|---|---|
| `keyprobe.c` | The probe |
| `build.sh` | Builds `research/tools/build/keyprobe/libnex5nkeyprobe.so` in `nex5n-arm:1` |
| `test/run.sh` | Every offline proof: the mock libObj, the real im.elf, ELF checks |
| `test/mock_obj.c` | Stand-in `libObj.so`: InputService, views and the event queue, calling the twelve through its own PLT |
| `test/t_keys.c` | Presses keys through the mock and checks that the probe stays invisible |
| `test/gotcheck.c` | Test helper: shows that the real libObj's own PLT call binds to the probe |

    sh research/hook/keyprobe/build.sh
    sh research/hook/keyprobe/test/run.sh       # ~2 min; exit status = failed checks

## How a key reaches the program

Found offline in libObj (2026-12-13):

    uipc -> InfraInput (I-InputRecv/Main/Event threads)
         -> InputService's callback: callback_convert (keys), callback_dial (wheel), callback_tp (touch)
         -> new Event(id, 4, 1)                         C  Event::Event, call libObj 0x2b5d54
         -> AbstractUtilityManager::pushEvent(ev)       P  call 0x116084, from 42 callers' helper 0x116080
         -> EventManager::push(ev)                      Q  call 0x5f0128, the app's event queue
         -> each view's ViewBase::Main: if its trigger table takes the event, its handler runs
            and it calls blogEventSequence(1, view id, 0, ..., ev)    B  call 0x524016

InputService registers its keys with `InfraInput::SetCallback` (S) and
`InfraInput::SetEventKeyList` (K: 12-byte entries {key code, event id, status}).

**Event ids** (InputService's key list, libObj `.data` 0xcfae2c). For keys, the low nibble says what
happened: **+2 pressed, +1 released, +4 repeat while held** (callback_convert: status 1 → +2,
or +4 with the repeat flag; status 0 → +1). Only the arrows repeat.

| Key | Key code | Event id | | Key | Key code | Event id |
|---|---|---|---|---|---|---|
| S1 (half press) | 0x1f1 | 0x15010010, 0x15010020 | | UP | 0x3 | 0x15010090 |
| S2 (shutter) | 0xa7 | 0x15010030 | | DOWN | 0x30 | 0x150100a0 |
| POWER | 0x2 | 0x15010040 | | RIGHT | 0x1af | 0x150100b0 |
| PLAY | 0x1f7 | 0x15010050 | | LEFT | 0x15 | 0x150100c0 |
| MOVIE | 0x1f0 | 0x15010060 | | DELETE (soft key B) | 0x1f8 | 0x150100d0 |
| MENU (soft key A) | 0x1ab | 0x15010070 | | wheel right / left | 0x10000004 / 3 | 0x15070070 / 0x15070080 |
| ENTER (centre, C) | 0x1ac | 0x15010080 | | touch | 0x6000001 | 0x11013001 |

The remote (0x1502xxxx), HDMI-CEC (0x1503), USB (0x1504), lens (0x1505), hot shoe (0x1506) and
eye sensor (0x1507004x–6x) have ids too. The wheel's events have no status nibble; they carry
parameters 0x1a (current) and 0x1b (previous). Every key event carries parameter 0x1f (ex_info).
Soft key A/B/C = MENU/DELETE/ENTER is inferred from the names, not checked.

## The candidates

All twelve are exported by libObj and called through libObj's own PLT (one `R_ARM_JUMP_SLOT`
each, no `DT_SYMBOLIC`), so a preloaded definition wins. Members take `this` first.

| Tag | Function | Expected return address | Logged |
|---|---|---|---|
| `P` | `AbstractUtilityManager::pushEvent(Event *)` | `libObj+0x116089` | every key event (repeats thinned), the first 20 others |
| `Q` | `EventManager::push(Event *)` | `+0x5f012d` from P; 13 other sites | key-like events not from P; first 2 per call site |
| `C` | `Event::Event(ulong id, uchar, uchar)` | `+0x2b5d59` (InputService) | key-like ids from elsewhere; first 3 from InputService |
| `S` | `InfraInput::SetCallback(int *, cb)` | `+0x2b63fb` | all |
| `K` | `InfraInput::SetEventKeyList(int, list *, n)` | `+0x2b6425` | all, each list's entries once |
| `G` | `InfraInput::GetEventStatus(int, int ev, out *)` | `+0x2b6643` and 3 more | when an id's status changes |
| `B` | `blogEventSequence(..., Event *)` | `+0x52401b` (ViewBase::Main) | key events a view took |
| `V` | `blogEventSequence(7 ints)` | `+0x5241b1/df` load, `+0x524219` unload | views loading and unloading; first 3 per other site |
| `W` | `blogEventSequence(6 ints)` | 8 framework sites | first 2 per site |
| `O` | `ViewBase::openView(const char *, int)` | 124 sites | all, with the view's name |
| `X` | `ViewBase::closeView(const char *)` | 5 sites | all |
| `T` | `IdSoTable::add(int id, const char *so, const char *)` | 673 sites | views only ("view…" libraries): view id ↔ library |

For the shelf, `P` is the hook point: one call site, every key event, on the input thread, with
the Event before anyone else owns it. `EventManager::push` drops an event whose byte +9 is
neither 0 nor 1 and returns 0; `pushEvent` returns nothing.

Who owns the Event: InputService's callback makes it with `operator new` + `Event::Event`, adds
the PrmNumber, and puts the pointer on its own list (0x2b5ed6). It then calls `pushEvent` for
each one, frees only its list node, and never touches the Event again. `EventManager::push` keeps
the pointer in its queue (mutex-locked); the queue's consumer frees it. So in a `pushEvent`
wrapper, the Event belongs to whoever has it:
- **drop**: don't forward; free it the way callback_convert's own error path does,
  `Event::~Event(ev)` (`_ZN5EventD1Ev`, libObj) then `operator delete(ev)` (`_ZdlPv`, libObj's
  libstdc++). Get both with `dlsym` so NEEDED stays libsonyc/libsonydl.
- **hold**: keep the pointer and call the real `pushEvent(self, ev)` later, with the same `self`.
  Forward in order (the press before its release). The wrapper runs with InputService's
  semaphore held, so it must never wait.

## The log

`NEX5N_PROBE_LOG`, or else `NEX5N_LOG`. Use a file of its own on the camera, e.g.
`NEX5N_PROBE_LOG=/tmp/nex5n-keys.log`: both libraries cap their own lines at 2000.

    [key] load pid=.. libObj=0x.. max=2000
    [key] real P pushEvent = libObj.so+0x5f0125 site libObj.so+0x116089
    [key] T#2 t=.. tid=.. ra=libObj.so+0x.. id=<n> so=viewStlRecClassic.so ViewStlRecClassicToInstance
    [key] P#5 t=.. tid=.. ra=libObj.so+0x116089* ev=0x15010092 UP.press d=4 k1f=0x0
    [key] B#3 t=.. tid=.. ra=libObj.so+0x52401b* vm=1 view=<n> type=0 a=.. b=.. c=.. ev=0x15010092 UP.press d=4 k1f=0x0
    [key] P#9 ... ev=0x15010091 UP.release d=4 k1f=0x0 (after a run of 12 repeats)

(The format; ids and offsets marked `..` or `<n>` are only known on the camera.)

- `*`: the call came from the site expected on the camera. `t`: `CLOCK_MONOTONIC` s.ms.
  `tid`: the Linux thread. `d=4`: the Event's destination byte; `kNN=`: its parameters.
- Thinning: an arrow held down logs its first 3 repeats, then every 32nd, and the release says
  how many there were. Each candidate has a line budget (P 1100, B 600, T 260, ...), so start-up
  can't use up the log. At most `NEX5N_PROBE_MAX` lines in all (default and ceiling 2000); the last
  one says `log full`. Calls are always forwarded.
- `NEX5N_PROBE_OFF`: forward only. Outside im.elf (no libObj) it logs nothing, unless the log is `-`.

What to do on the camera (owner's OK first: it means adding the probe to the hook's preload):
press each key once on the shooting screen (MENU, centre, soft key B, PLAY, MOVIE, the four
arrows, the wheel 3 notches right and 2 left, hold DOWN for 3 s, half-press, one photo), then
the same few in Sony's menu and in playback. Read from the log:
- each key's `P` line: the id and the press/release/repeat nibble are confirmed or not;
- a `B` line right after a `P` line: a view took that key, and `view=` says which (`T` maps the
  id to its library, `O`/`X`/`V` show screens opening, closing, loading). No `B` line on the
  shooting screen = Sony's shooting views don't use that key there.

## Proven under qemu (`test/run.sh`, 2026-12-13): 63 checks, 0 failed

- **Mock** (Thumb, `--use-blx`; all twelve called through the mock's own PLT):
  - The same checks pass with and without the probe, and the output is identical: checksums of
    every argument each real function saw (stack arguments 5–7 included), of the queued event
    ids in order, and of every return value the callers saw.
  - The log decodes the key list (`0x1f1>0x15010010 ...`), presses, releases, 10 repeats
    (3 logged, then `after a run of 10 repeats`), the wheel's notches (`k1a=0x2`), DELETE's
    ex_info, GetEventStatus while held (1) and released (0). It shows the view that took each
    key (16 `B` lines, none for MENU), the 3 views' ids and libraries (not the model's),
    openView/closeView names, view load/unload and key-like events from other producers.
  - 1500 extra presses: P stops at its 1100-line budget, B at 600, C at 100, the log at 1848
    lines; the totals stay exact and forwarding is unchanged. `NEX5N_PROBE_MAX=40`: 40 lines, the
    last `log full`; 99999 is clamped to 2000. `NEX5N_PROBE_OFF` writes nothing; `NEX5N_LOG` is the
    default; busybox (no libObj) stays silent.
- **Real im.elf** (it stops at `/dev/uipc` and then segfaults, with or without any preload):
  - All twelve resolve in libObj.so at exactly their `nm` addresses (`0x5f0125`, `0x5f174b`,
    `0x3351b5`, `0x60a833`, `0x60a91d`, `0x60b94b`, `0x31f61f`, `0x31f68d`, `0x31f5e7`,
    `0x524705`, `0x5247b1`, `0x455959`).
  - With `LD_PRELOAD=/tmp/t/libnex5nhook.so:/tmp/t/libnex5nkeyprobe.so` (colon-separated) both
    load and log into the same `NEX5N_LOG`.
  - Lazy binding, as on the camera: before their first call, libObj's 12 jump slots point at its
    own binding stub. A call into libObj's PLT stub for `Event::Event` (`0xe2a2c`, the stub
    InputService's `blx` at `0x2b5d54` enters) makes the loader bind libObj's slot `0xcde960` to
    `libnex5nkeyprobe.so:_ZN5EventC1Emhh`. The probe logs the call, and the real constructor builds
    the event (`id=0x15010092 dest=4 refcount=1`). Without the probe the slot binds to libObj.
- **ELF:** 21.3 KB (17.5 KB stripped), 2 PT_LOADs, no symbol versioning, `Tag_CPU_arch: v6K`,
  no ARMv7 instructions. NEEDED: only `libsonydl.so` and `libsonyc.so`. Exports: exactly the
  twelve. Undefined: `close dladdr dlsym getenv getpid open raise write`, all in libsonyc/libsonydl.

## Not proven offline

These only show on the camera:
- That keys arrive through `P` at all, and the nibble meaning (press +2, release +1, repeat +4).
- Which keys Sony's shooting screen leaves unused (no `B`), and which view ids are which screens.
- How often the hot candidates (`C`, `Q`, `W`) fire. Unlogged calls cost a few atomic operations.
- That writing about 300 start-up lines (mostly `T`) to the flash `/tmp` doesn't slow the boot much.
