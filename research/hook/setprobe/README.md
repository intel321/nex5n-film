# The settings probe (offline, firmware 1.00)

`libnex5nsetprobe.so` is preloaded into `im.elf`, next to the hook. It answers one question for
the film shelf: **how does Sony's menu set ISO, white balance (colour temperature) and Creative
Style, so the hook can do the same when a film is loaded?** It wraps eight functions (seven in
`libObj.so`, one in `libbackup.so`). Each wrapper calls the real function with the same arguments
and returns its result. It only logs.

| File | What |
|---|---|
| `setprobe.c` | The probe |
| `build.sh` | Builds `research/tools/build/setprobe/libnex5nsetprobe.so` (and `.stripped.so`) in `nex5n-arm:1` |
| `test/run.sh` | Every offline proof: the mock libObj, the real im.elf, ELF checks |
| `test/mock_obj.c` | Stand-in `libObj.so`: request path, queues, a CAMERA model, backup; calls the candidates through its own PLT |
| `test/t_set.c` | Plays the three menus against the mock and checks that the probe stays invisible |
| `test/gotcheck.c` | Test helper: libObj's own PLT call binds to the probe; the real function's event decoded |

    sh research/hook/setprobe/build.sh
    sh research/hook/setprobe/test/run.sh       # ~3 min; exit status = failed checks

## How a menu sets a value (found offline)

The three menus are views in `viewUnified2.so` (view ids from the key probe's camera log:
ISO 21, WB 40, custom WB 44, Creative Style 66). On a change, each calls

    ViewBase::requestModelExecute(view, "model/CAMERA", cmd, ParamList *)

through its PLT (68 calls in that library). In libObj that function turns the model name
into a model id (CAMERA = `0xb`) and the command into a command event
(`0x12000000 + model * 0x1000 + cmd`), then:

1. `AbstractUtilityManager::createRequestModelExecuteEvent(this, model, cmd_event, list)`: a new
   `Event(0x11004003)`, dest 2 (models), queue byte 0, the list, plus key 7 = model id and key 8 =
   command event. It doesn't use `this`.
2. `View::requestApplicationExecute(view, ev)`: adds key 6 = the view's id, then
   `EventManager::push` to the view's queue: the app's main queue, the one `g_pEvtMgr` points at.
3. The main thread's loop routes dest 2 to `ModelManager`, which runs `Event(cmd_event)` with the
   list on the model, synchronously. If the model is missing or not ready, it hands the request
   back as `Event(0x11004004)`, dest 4, through `ModelManager::pushEvent`.

Sony has a second path with no view. libObj `0x113484` calls `createRequestModelExecuteEvent` (its
`blx` at `0x1134c4` goes to the same PLT entry, `0xe2e9c`) and then
`AbstractUtilityManager::pushEvent`. That's the function the hook already wraps for keys. It sends
no key 6, and ModelManager reads key 6 but doesn't use it.

### The values

Read from the three views' setters. Each menu index maps to a code through a small table. The
names come from the 5N's menu order, and the reverse tables agree.

| Setting | cmd (event) | Keys | Values |
|---|---|---|---|
| ISO | `0x3f` (`0x1200b03f`) | `0x1ed` ISO code; AUTO also sends `0x1ee` = 0, `0x1ef` = 0 | AUTO 0, 100 `0x0b`, 200 `0x0e`, 400 `0x11`, 800 `0x14`, 1600 `0x17`, 3200 `0x1a`, 6400 `0x1d`, 12800 `0x20`, 25600 `0x23` (3 codes a stop) |
| White balance | `0x12` (`0x1200b012`) | `0x136` mode; `0x139` and `0x13c` the two filter shifts (-7…+7; the menu negates the second); `0x13f` colour temperature, C.Temp only | mode: AWB 1, Daylight 2, Cloudy 3, Shade 4, fluorescent 5–8, Incandescent 9, Flash `0xa`, Custom `0xb`, **C.Temp/Filter `0xe`**; temperature in 100 K: **5500 K = 55 (`0x37`), 3200 K = 32 (`0x20`)** |
| Creative Style | `0x26` (`0x1200b026`) | `0x17f` style; `0x182`, `0x185`, `0x188`: contrast, saturation, sharpness (-3…+3, probably in that order) | Standard 1, Vivid 2, Portrait 4, Landscape 5, Sunset `0xa`, **B/W 6** |

The menus read values back with `ViewBase::getModelInfo("model/CAMERA", ...)`. For WB they read
keys `0x138` (mode), `0x13b`, `0x13e` and `0x141` (temperature), each one above the key set. ISO
first checks `model/INH_WRAPPER` key `0x103`, probably whether ISO is locked in the current
shooting mode.

The WB and Creative Style views keep their own per-mode values in backup. They read them when the
menu opens and write them back with `BackupManager::Bkup_Write` when it closes: ids
`0x107067e`–`0x107069a` for WB (C.Temp's temperature is `0x1070684`, default `0x37`), and 18 ids
for the styles' adjustments. Whether the CAMERA model saves the live setting itself isn't traced.
The `K` lines will show it.

## Candidates for the hook, ranked

| # | What to call | Thread | Notes |
|---|---|---|---|
| 1 | `createRequestModelExecuteEvent(0, 0xb, 0x1200b000 + cmd, list)`, set byte +9 = 1, then the hook's `real_push(self, ev)` (`AbstractUtilityManager::pushEvent`, the `self` its wrapper already has) or `EventManager::push(g_pEvtMgr, ev)` | key thread (inside the hook's `pushEvent` wrapper) or frame thread | **Recommended.** This is Sony's own no-view path (`0x113484`). It does what InputService does for every key: `operator new`, list building, a push under the queue's mutex. It never waits, and the model runs later on the main thread. Byte +9 = 1 puts the event on the cross-thread queue and wakes the main loop, as Sony's other threads do (`0x1169ba`). With 0 it waits for the next wake. |
| 2 | `ViewBase::requestModelExecute(view, "model/CAMERA", cmd, list)` | main | Needs a live view object (+0x18 id, +0x24 queue, +0x7c utility manager). The hook has none. Shown only as the menus' path. |
| 3 | Writing backup ids (`Bkup_Write` / `Backup_write`) | any | **No.** CLAUDE.md forbids it without the owner's OK, and it wouldn't change the live setting. |

Building the list: everything below is exported by libObj (Thumb, so the address has bit 0 set)
and called through `dlsym`:

    list = ParamList::ParamList(operator new(8))            _ZN9ParamListC1Ev            0x31d020
    for each (key, value):
        p = PrmNumber::PrmNumber(operator new(0x10), value) _ZN9PrmNumberC1Ei            0x31f8d8
        ParamList::add(list, key, p)                        _ZN9ParamList3addEmP9ParamBase 0x31d114
    ev = createRequestModelExecuteEvent(0, 0xb, 0x1200b000 + cmd, list)   0x5f013a
    ((uint8_t *)ev)[9] = 1; push

`operator new` is `_Znwj`. After the push, the queue owns the event and its list.

For a film, send ISO `{0x1ed: code}`, WB `{0x136: 0xe, 0x139: 0, 0x13c: 0, 0x13f: 55 or 32}` and
Style `{0x17f: 1 or 6, 0x182: contrast, 0x185: saturation, 0x188: sharpness}`, with
`presets/PRESETS.md`'s values (films under ISO 100 use 100). Under qemu, step 2d builds exactly
this list with libObj's own constructors and calls the real `createRequestModelExecuteEvent`. The
event comes back as `0x11004003`, dest 2, queue 0, with keys `0x1ed` = `0x11`, 7 = `0xb`, 8 =
`0x1200b03f`. **Not proven offline**: that the model takes a request with no view id from another
thread, and that the screen and menus follow. The camera test below answers both.

## The candidates the probe wraps

All are exported and called through PLTs. libObj's own calls are bound lazily, one
`R_ARM_JUMP_SLOT` each, no `DT_SYMBOLIC`. Members take `this` first; `Bkup_Write` and
`Bkup_Read` are static.

| Tag | Function | libObj address (slot) | Expected return address | Logged |
|---|---|---|---|---|
| `R` | `ViewBase::requestModelExecute(const char *, ulong, ParamList *)` | `0x5244ad` (`0xcdf6c8`) | `viewUnified2.so+0x17d89` ISO, `+0x1ad47` WB, `+0x29a23` Style, `+0x2b2ef/305/391/3db` custom WB | per model + cmd: first 12, then on changes, 40 at most; 250 lines for other sites, 150 kept for the menus |
| `E` | `AbstractUtilityManager::createRequestModelExecuteEvent(int, ulong, ParamList *)` | `0x5f013b` (`0xcdea7c`) | `libObj+0x5244f1` (from R), `+0x1134c9` (no-view path) | per model + command event, same thinning; every 32nd line has all counts |
| `A` | `View::requestApplicationExecute(Event *)` | `0x5f45cb` (`0xcdf46c`) | `libObj+0x524513` | requests per view: first 20, then on changes, 40 at most; other ids 3 |
| `Q` | `EventManager::push(Event *)` | `0x5f174b` (`0xcde980`) | `+0x5f5909` views, `+0x5f012d` pushEvent, `+0x1169b9` other threads, `+0x5f1fbf` ModelManager | `0x11004003`/`0x11004004` per site + command: first 6, then on changes, 12 at most; other events once per (queue, site) |
| `G` | `ViewBase::getModelInfo(const char *, int, ParamList *out, const ParamList *in)` | `0x524517` (`0xcdf6c0`) | many | per model + info + input: first 2, then when the output changes, 12 at most |
| `W` | `BackupManager::Bkup_Write(int id, const void *)` | `0x2f9bcb` (`0xcdeabc`) | many | per id: first 3, then on changes, 10 at most |
| `B` | `BackupManager::Bkup_Read(int id, void *)` | `0x2f9bbf` (`0xcde8d8`) | many | per id: first, then on changes, 6 at most |
| `K` | `Backup_write(int mode, int id, const void *)` (libbackup `0xfbd`) | — | every library's writes; `Bkup_Write` uses mode `0x107`, retrying with `0x87` | per id: first 3, then on changes, 10 at most |

Line budgets: R 400, E 300, A 120, Q 250, G 300, W 200, B 150, K 200. They add up to 1920, and
the log stops at 2000.

## The log

`NEX5N_PROBE_LOG`, or else `NEX5N_LOG`. `stage1_live.py --setprobe` sets
`NEX5N_PROBE_LOG=/tmp/nex5n-set.log`, and `--setlog` reads it.

    [set] load pid=.. libObj=0x.. g_pEvtMgr=libObj.so+0xdc2e40 max=2000
    [set] real E createRequestModelExecuteEvent = libObj.so+0x5f013b site libObj.so+0x5244f1
    [set] R#5 t=.. tid=.. ra=viewUnified2.so+0x1ad47 (WB menu) view=40 model=model/CAMERA cmd=0x12 params k136=0xe k13f=0x20
    [set] E#5 t=.. tid=.. ra=libObj.so+0x5244f1* model=0xb cmd=0x1200b012 (CAMERA cmd 0x12) -> ev=0x11004003 d=2 b=0 k136=0xe k13f=0x20 k7=0xb k8=0x1200b012 this=0x..
    [set] A#5 ... view=40 mgr=0x.. (=g_pEvtMgr) ev=0x11004003 d=2 b=0 ...
    [set] Q#.. ... ra=libObj.so+0x5f5909 mgr=0x.. (=g_pEvtMgr) ev=0x11004003 d=2 b=0 ... k6=0x28
    [set] K#.. ... mode=0x107 id=0x.. data=0x.. rc=0

(The format. Values marked `..` are only known on the camera.)

- `*`: the call came from the site expected on the camera. `t`: `CLOCK_MONOTONIC` s.ms.
  `tid`: the Linux thread. `d`: the event's destination. `b`: its queue byte. `kNNN=`: PrmNumber
  parameters (other types print as `kNNN:tT=raw`). Negative values print in decimal.
- At most `NEX5N_PROBE_MAX` lines (default and ceiling 2000); the last one says `log full`.
  `NEX5N_PROBE_OFF`: forward only. Outside im.elf (no libObj) it logs nothing, unless the log is `-`.

## Camera test plan

This needs the owner's OK, since it adds the probe to the hook's preload. Run
`stage1_live.py --install --setprobe`, then `--reboot`. Use `--setprobe` without `--probe`:
`--probe` adds `NEX5N_PROBE_MAX=20` to `env.txt`, and that would cap this probe too. Put the camera
in P, A, S or M, since ISO may be locked in the auto modes. Then, on the shooting screen:

1. **ISO**: 100, then 400, then AUTO, then 3200. Leave the menu.
2. **White balance**: Daylight, then C.Temp./Filter at 3200 K with no shift, then 5500 K, then
   5500 K with one step on each shift axis, then AWB. Leave the menu.
3. **Creative Style**: B/W, then Standard, then Standard with contrast +1. Leave the menu.
4. Take one photo, then run `--setlog`.
5. Power off and on (a snapshot resume), then `--reboot` (a cold boot). After each, check ISO,
   WB and the style on screen, and run `--setlog` again.

Read from the log:
- `R` lines tagged `(ISO menu)`, `(WB menu)`, `(Creative Style menu)` confirm or correct the
  table above: ISO 400 is `k1ed=0x11`, 3200 K is `k13f=0x20`, B/W is `k17f=0x6`.
- `E` lines confirm the model id `0xb` and the command events `0x1200b03f`, `0x1200b012` and
  `0x1200b026`: the numbers the hook will send.
- `A` and `Q` lines show which queue the menus use (`=g_pEvtMgr`?), with the queue byte and the
  thread. Compare the queue in the `Q` line from `+0x5f012d` (key events through `pushEvent`):
  if it's the same, the hook's `real_push(self, ev)` reaches the same queue.
- `Q` lines with `0x11004004` mean the model bounced a request. There should be none.
- `K`/`W` lines after each change show what is saved, and by whom: the model, or the view at
  close. The step 5 checks show whether a setting survives.
- `G` lines show the keys the menus read back.

## Proven under qemu (`test/run.sh`, 2026-12-13): 84 checks, 0 failed

- **Mock** (Thumb, `--use-blx`; its internal calls go through its own PLT):
  - The same 24 checks pass with and without the probe, and the output is identical. That covers
    checksums of every argument each real function saw (including getModelInfo's fifth argument,
    on the stack), of the queued event ids in order, and of every return value. The model's
    state matches too: ISO, WB mode, colour temperature, shifts, style and sharpness.
  - The log decodes the three menus' requests (ISO 400, AUTO, 3200; WB Daylight, C.Temp 3200 K
    and 5500 K, a shift of `-3`, AWB; B/W, and Standard +1 +1 -1). It shows the event the requests
    become (`0x11004003`, d=2, keys 7/8, then key 6 at the queue), the view's queue
    (`=g_pEvtMgr`), a busy model's `0x11004004`, a request with no list, polling (100 identical
    `getModelInfo` calls give 2 lines, then 1 line per change), and backup reads, writes and
    `Bkup_Write`'s retry with mode `0x87`.
  - 1500 extra requests over 70 commands: R stops at its 250 lines for non-menu sites, E at 300,
    Q at 250, and the log at 903 lines. Totals stay exact and forwarding is unchanged. 100
    requests of one command: R and E stop at 40 for that command, A at 40 for that view, Q at 12.
    `NEX5N_PROBE_MAX=40` gives 40 lines, the last `log full`; 99999 is clamped to 2000.
    `NEX5N_PROBE_OFF` writes nothing. `NEX5N_LOG` is the default. busybox (no libObj) stays
    silent, and `stage1_live.py`'s load check (`set. load` with the log on stderr) passes.
- **Real im.elf** (it stops at `/dev/uipc` and segfaults, with or without any preload):
  - All seven libObj candidates resolve at exactly their `nm` addresses, `Backup_write` resolves
    to `libbackup.so+0xfbd`, and `g_pEvtMgr` to `libObj.so+0xdc2e40`.
  - With `LD_PRELOAD=/tmp/t/libnex5nhook.so:/tmp/t/libnex5nsetprobe.so`, both load and log into
    the same `NEX5N_LOG`.
  - Lazy binding: before their first call, libObj's 7 slots point at its binding stub. A call
    into libObj's PLT entry for `createRequestModelExecuteEvent` (`0xe2e9c`, reached by
    requestModelExecute's veneer at `0x524f04` and by `0x1134c4`) binds slot `0xcdea7c` to the
    probe. The real function then returns the event described above, and the probe's `E` line
    decodes it exactly. Without the probe, the slot binds to libObj.
- **ELF:** 16.6 KB (13.1 KB stripped), 2 PT_LOADs, no symbol versioning, `Tag_CPU_arch: v6K`,
  no ARMv7 instructions. NEEDED: only `libsonydl.so` and `libsonyc.so`. Exports: exactly the
  eight. Undefined: `close dladdr dlsym getenv getpid open raise write`, all in libsonyc/libsonydl.

## Not proven offline

- The menu index to code tables against the camera: the order comes from the 5N's menus.
- That the camera's menus call R from the tagged sites, and which thread runs the model.
- Whether a request from the key thread with no view id is applied, shows on screen, and lasts.
- Whether the WB menu shows a C.Temp value the hook set: it reads its own backup copy
  (`0x1070684`) when it opens.
- How often `getModelInfo` and `EventManager::push` fire on the camera. Calls that aren't logged
  cost a gate lookup (up to 80 slots) and a few atomic operations.
