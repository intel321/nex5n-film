# The once-per-shot probe (offline, firmware 1.00)

`libnex5nprobe.so` is preloaded into `im.elf`, next to the hook or on its own. It answers one
question on the camera: **which function runs exactly once per still photo?** It wraps eight
candidates in `libmpr.so`, the Sony library that writes image files. Each wrapper calls the real
function with the same arguments and returns its result. It only counts calls and logs them. The
owner takes, say, 3 photos, and the log shows which candidate fired 3 times.

| File | What |
|---|---|
| `nex5n_probe.c` | The probe |
| `build.sh` | Builds `research/tools/build/probe/libnex5nprobe.so` in `nex5n-arm:1` |
| `test/run.sh` | Every offline proof: mock libObj/libmpr, the real im.elf, ELF checks |
| `test/mock_mpr.c`, `test/mock_obj.c` | Stand-ins for `libmpr.so` and `libObj.so`; their calls go through PLTs, like the real ones |
| `test/t_probe.c` | Takes N "photos" through the mocks and checks that the probe stays invisible |

    sh research/hook/probe/build.sh          # ~3 s
    sh research/hook/probe/test/run.sh       # ~10 s; exit status = failed checks

## The candidates

Found offline, reading the code (2026-12-13). Evidence and ranking:
`research/camera/2026-12-13/shot/report.md` (git-ignored).

| Tag | Function (`libmpr.so`) | Reached from | Expected return address |
|---|---|---|---|
| `W` | `MprIf::WriteStill(WriteStillParam *, StillInfo *, ulong)` | libObj's PLT: the only call site is in `MprAcsr::WriteStill`. That is reached from `ObjStillRecorder::RecordStill` (from `RecordImage`) and `ObjStillRecorder::WriteStill` | `libObj+0x716909` |
| `D` | `MprMonCtrl::ConPutWriteStill(Cb_WriteStill *) const` | libmpr's own PLT: the callback that runs when a write finishes. `+0x20` holds the written file's path | `libmpr+0x40ff3f` |
| `L` | `MprIfLog::WriteStill(WriteStillParam *)` | libmpr's own PLT, from both `MprIf::WriteStill` overloads | `libmpr+0x179bfb` |
| `F` | `MprIf::FlushWriteStill` | libObj; called in a loop until flushed (≥ 1 per photo) | `libObj+0x716a55` |
| `E` | `MprIf::EncodeStill` | libObj | `libObj+0x717b75` |
| `R` | `MprIf::SetRemainCaptureCount` | libObj (`ObjStillRecorder::WriteStill` only) | `libObj+0x719389` |
| `N` | `MprIf::ReserveEntryNumbers` | libObj (`ObjCntMgr`, asynchronous) | `libObj+0x63a86f` |
| `X` | `MprIf::SetExifInfo` | libObj (on=1 and on=0 around each write) | `libObj+0x7164e3` |

All eight have `R_ARM_JUMP_SLOT` relocations in the caller, and neither library has `DT_SYMBOLIC`.
So a preloaded definition wins, for libmpr's calls to itself as well. The C++ members are defined
under their mangled names, with `this` first.

## The log

`NEX5N_PROBE_LOG`, or else `NEX5N_LOG` (the hook's file; both libraries append whole lines to it):

    [shot] load pid=371 libObj=0x40048000 libmpr=0x... max=50
    [shot] real W WriteStill = libmpr.so+0x179beb expect ra libObj.so+0x716909
    ...
    [shot] W#3 WriteStill ra=libObj.so+0x716909* t=812.345 tid=455 at_ra=3 rc=0 n=1
           date=2026-12-13T15:42:03 cat=0 burst=1/1 mmgr=0x.. retpath=0x.. max=101
           prev=<previous file's path> fileno=.. dir=100 ext=JPG | W=3 D=2 L=3 F=2 E=0 R=0 N=0 X=6
    [shot] D#3 WriteStillDone ra=libmpr.so+0x40ff3f* ... path=<written file> fileno=.. dir=.. ext=..

(Each record is one line; it is wrapped here.)

- `*` after the return address: the call came from the site expected on the camera.
- `t`: `CLOCK_MONOTONIC`, s.ms. `tid`: the Linux thread. `at_ra`: calls so far from that return
  address.
- `| W=.. D=..`: the running count of every candidate.
- Each candidate logs its first `NEX5N_PROBE_MAX` calls (default 50), then every 10th call.
- `NEX5N_PROBE_OFF`: forward only, log nothing.
- Outside im.elf (no `libmpr.so` in the process) it logs nothing, unless the log is `-`.
- im.elf never exits, so the `total` lines (per return address) only appear in tests.

What to read from a 3-photo test: the candidate whose count went up by exactly 3, with `*`. Expected:
`W` and `L` +3 (`L` follows `W`), and `D` +3 with `fileno` matching the card. `F` is likely more than
3. The same test in RAW+JPEG tells whether `W` counts photos or files; there, `D`'s `fileno`
dedupes, since the JPG and the ARW share a number.

## Rules it keeps

No malloc, no locks, never waits. It reads only the argument structures it is given, plus the
access-path buffer that libObj passes (101 bytes at most, printable characters only). Counters are
atomic (`ldrex/strex`). Timestamps and thread ids come from raw syscalls (`clock_gettime`, `gettid`),
so there is no question about libsonyc's NetBSD-style ABI. Log lines are built on the stack and
written with open/append/close; keep the log on tmpfs if possible. It is built with
`-fvisibility=hidden`, so only the eight symbols are exported.

## Proven under qemu (`test/run.sh`, 2026-12-13): 0 failed checks

- **Mocks** (Thumb, `--use-blx`). The mock libObj calls the mock libmpr through its PLT; the mock
  libmpr calls `MprIfLog::WriteStill` and `ConPutWriteStill` through its own PLT.
  - 3 photos with and without the probe: every real function runs once per call, with the same
    arguments and return values (17 checks in `t_probe`).
  - The log shows `W=3 L=3 D=3 X=6` and the call sites (from objdump). It shows the
    `WriteStillParam` fields, the previous photo's file name at the next `W`, and at `D` the written
    file's `fileno=1003 dir=100 ext=JPG`, marked `(=retpath)`.
  - `NEX5N_PROBE_MAX=1`, 25 photos: `W` lines #1, #11 and #21 only, total 25.
  - `NEX5N_PROBE_OFF` writes no log. `NEX5N_LOG` is the default. busybox (no libmpr) stays silent.
- **Real im.elf**, probe preloaded:
  - All libraries resolve.
  - The load line gives libObj at the base qemu `-strace` shows. All 8 real functions resolve in
    libmpr.so at exactly their `nm` addresses (`0x179beb`, `0x3d5f6b`, `0x3e87eb`, `0x179c21`,
    `0x179b8d`, `0x17ceb9`, `0x17e0a5`, `0x179b59`, | 1 for Thumb).
  - im.elf then stops at `/dev/uipc`, as expected.
  - With `LD_PRELOAD="/tmp/t/libnex5nhook.so /tmp/t/libnex5nprobe.so"`, both libraries load and
    log into the same file.
- **ELF:**
  - 16.6 KB (13.4 KB stripped), 2 PT_LOADs, no symbol versioning, `Tag_CPU_arch: v6K`, no
    ARMv7 instructions.
  - NEEDED: only `libsonydl.so` and `libsonyc.so`.
  - Undefined: `close dladdr dlsym getenv getpid open raise write`. All are in libsonyc or
    libsonydl; `raise` comes from libgcc's divide-by-zero handler.

## Not proven offline

These only show on the camera:
- That the camera's normal shots go through `W`.
- That libObj's access-path pointer is non-null (otherwise `D` never fires, and `prev=` is
  missing).
- What RAW+JPEG and burst do.
