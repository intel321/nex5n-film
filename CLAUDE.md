# NEX-5N film camera: directions for Claude

## Goal

Make the owner's Sony NEX-5N shoot like a film camera, in the spirit of HNGSeries' M-Film (Canon
cameras with Magic Lantern): load a film, shoot without looking, develop the roll with the film's
look. The owner chose two tracks on 2026-12-12, in this order:

1. **The kit**: works now, camera untouched. NEX-5N presets for M-Film's 68 films, a camera
   guide, and M-Film's open-source darkroom running in Docker.
2. **On-camera research** toward an M-Film-style film OS on the 5N itself. See
   `research/NOTES.md`.

## Facts that shape everything (checked 2026-12-12)

- **The 5N can't install camera apps.** fwtool.py's `devices.yml` lists it as CXD4132 with no
  `apps`, so the only Sony port of M-Film (Perry76/mfilm-sony, an Android camera app) can't run on
  it. The NEX-5R/5T/6 share the chip and can.
- **Smart App Control is on** on this PC, and it blocks unsigned `.exe` files: the Darkrooms app,
  the prebuilt `mfilm-engine.exe` and `pmca-console.exe`. Python and its compiled packages
  (rawpy, pycryptodomex) do load. Native code is built and run in Docker. Turning Smart App Control
  off is permanent short of reinstalling Windows: never suggest it as the easy way.
- **Docker works** since 2026-12-13 (Virtual Machine Platform on, WSL 2; engine 29.7.2). Docker
  Desktop is installed per user, in `%LOCALAPPDATA%\Programs\DockerDesktop`, not Program Files, and
  doesn't start by itself: the launcher starts it.
- **No OneDrive.** Windows' Pictures and Documents folders point into OneDrive, which the owner
  doesn't want used. Prints default to `%USERPROFILE%\Documents\M-Film Darkroom`, a plain local
  folder. Don't use `GetFolderPath('MyPictures')`.
- **Firmware 1.02 is unpacked** (2026-12-13, with the owner's OK) into
  `research/firmware/unpacked/` (git-ignored). Stage 0 findings are in `research/NOTES.md`.

## Layout

| Path | What |
|---|---|
| `darkroom/Dockerfile` | Linux image: fetches Perry76/mfilm-sony at a pinned commit, compiles M-Film's darkroom engine with gcc, installs rawpy/pillow/numpy |
| `darkroom/docker_main.py` | Runs the upstream `server.py` unchanged, with three patches at run time: the Linux engine, listening on all interfaces, `/card` as the card |
| `darkroom/Start-Darkroom.ps1`, `.bat` | Windows launcher: starts Docker, builds once, mounts the card read-only (falls back to copying ARWs to `%LOCALAPPDATA%\nex5n-darkroom\card`) and the prints folder, opens `http://127.0.0.1:8765/` |
| `darkroom/tests/check_arw.py` | Checks the RAW path (rawpy → MFRAW) on an ARW, no engine needed |
| `presets/make_presets.py` | Writes `PRESETS.md` and `cards.html` from M-Film's film data. Never edit those two by hand |
| `docs/CAMERA-SETUP.md` | Camera settings, loading a roll, shooting, developing |
| `research/NOTES.md` | On-camera research: what's known, the plan by risk, rules, session log |
| `research/firmware/` | Sony's NEX-5N 1.02 updater (git-ignored) |
| `samples/` | One NEX-5N ARW from raw.pixls.us for tests (git-ignored) |

## Track 1, the kit

**Done:** the 68 presets, the camera guide, the darkroom's Dockerfile, wrapper and launcher. The RAW
path checked on the NEX-5N sample: 4920 × 3276 RGGB, black 512, white 16383, as-shot WB, grouped
as a roll.

**Tested 2026-12-13, all passed:**

- The image builds (`films: 68, colour tables: 68`). pip versions are pinned in the Dockerfile.
- `Start-Darkroom.ps1 -Card .\samples` starts it. The page lists the card as `/card` and finds one
  roll, `NEX-5N, 2012-07-15`.
- Developed the sample through the API (`POST /api/develop`) with Portra 400, Tri-X 400 and
  CineStill 800T, at S (720 × 480) and Full (4920 × 3276), in 2.5–6.6 s a print. Prints checked by
  eye: no cast (Tri-X neutral; CineStill cool, as daylight on tungsten film should be), no clipping,
  grain visible at 100%, coarsest on Tri-X.

**Next:**

1. A real card, tested 2026-12-13 (the camera on USB as `D:`): Docker Desktop **can't** mount a
   drive that appeared after it started (`bind source path does not exist`). The launcher now
   falls back to copying the ARWs to its cache when `docker run` fails, as well as when `/card` is
   empty, and that works. Still to do: develop a real roll. The owner's card held JPEGs only
   (340), so the camera needs RAW + JPEG first (`docs/CAMERA-SETUP.md`).
2. Ideas, not promised: a QR code on each roll card so the darkroom picks a roll's film from its
   first frame; an "unload roll" tidy-up that archives developed RAWs.

## Track 2, on-camera research

Follow `research/NOTES.md`: stages 0–4 by risk, rules and a session log. Stage 0's inventory is
done. Stage 1 is done (2026-12-13): `research/stage1.py` read the camera (firmware 1.00) through
the updater shell and saved a full NAND backup to `research/camera/` (git-ignored).
`research/stage1_live.py` read the live system through service mode. That needs the libusb-win32
driver (Zadig) on `054C:0579` and `054C:0336`, and while it's on `0579` the camera doesn't show up
as a drive; it was removed again on 2026-12-13. Key result: the camera program `im.elf` draws from
userspace (`/dev/mem`, `/dev/uio0`), and keys and touch come over uipc; there are no Linux fb or
input devices. Memory is tight (Linux has 80 MB, 0.7 MB free). **The screen's OSD plane is
found:** 640 × 480 RGBA4444 at physical `0x859BF000`, with a second buffer at `0x85929000`. It was
read with `stage1_live.py --dd` and decoded with `research/od_to_bin.py`. Offline (`research/re/`,
Docker): `im.elf` draws with the GPE 2D engine, and shows a frame by sending an `OsdImageSize`
message (the address) to Sony's display component VDF; the message is built at `libObj.so`
`0x5a1d98`. Ghidra (`research/re/ghidra/`, Docker, JDK 25): each frame is a GRM bitmap, and the
17 exported `GRM_*` functions (`GRM_screenGetOnBitmap`, `GRM_bitmapWriteLockBits`,
`GRM_gpermRectblit`, …) are all called through the PLT. So a library preloaded into `im.elf`
(Sony's loader honours `LD_PRELOAD`) can hook a frame and draw into it. Done offline 2026-12-13,
details in NOTES:
- **The toolchain:** `research/toolchain/` (Docker `nex5n-arm:1`, qemu; Sony's userland is
  NetBSD-derived). Test libraries load and hook under Sony's loader; `test.sh` proves it.
- **The hook design:** wrap `GRM_bitmapGetPhysicalAddress` where the return address is
  `libObj + 0x59edef`, and draw with `GRM_bitmapWriteLockBits(bmp, 0, &bits)`.
- **The launch paths:** (A) RAM only, restart `im.elf` with `LD_PRELOAD` from the service shell
  (risky: dark screen → battery pull); (B) lasting, `/setting/mode/dmode` + `/setting/env.txt`,
  then a cold boot. A normal power-on resumes a RAM snapshot. Both need the owner's OK.

**The film OS runs on the camera (2026-12-13, tested by the owner).**

`research/hook/` builds `libnex5nhook.so`, 26 KB. It lives on the settings partition as
`/setting/nex5n.so`, with `/setting/env.txt`, `/setting/mode/dmode` (`3`), a one-shot arm file
and the roll file `/setting/nex5n.roll`. `init` preloads it into `im.elf` on a cold boot. It does
three things:

- **The strip:** film and frame (`TRI-X 400  9/24`) at the top left of every frame, drawn
  straight into the OSD plane through `/dev/mem`.
- **The counter:** it wraps libmpr's `ConPutWriteStill`, which fires once per saved photo.
  - RAW + JPEG and burst count once a shot, and the count survives a power-off.
  - It stops at the roll's end, where the strip turns amber.
- **The film shelf:** M-Film's 68 films, opened by the lower-right soft key. Sony never sees that
  key; the owner chose to lose its Help Guide and playback delete.
  - Up/down or the wheel move, left/right pick 24 or 36, and the centre loads the roll at 0.
  - MENU or the soft key close it. The shutter closes it and still shoots.
  - Keys come through libObj's `AbstractUtilityManager::pushEvent`.

Not done: ISO and white balance stay manual (`presets/PRESETS.md`), and the darkroom doesn't know
which film a roll was.

`stage1_live.py` modes. All but `--check`, `--status` and `--keys` write to the camera; in
automode (see Rules) they run without asking:
- `--install`: writes the hook and keeps the roll. `--probe` and `--keyprobe` add the research
  probes.
- `--reboot`: drops the snapshot, then `reboot -f`. This is the only cold boot that works; a
  battery pull resumes the old snapshot.
- `--uninstall`: removes everything.
- `--roll "FILM" N`: loads a roll from the PC.
- `--check`: a full read.
- `--status`: about 7 s; the roll and the hook's last log lines.
- `--keys`: the key probe's lines.

Safety:
- A boot that doesn't reach 300 drawn frames leaves the hook disarmed on the next cold boot.
- `NEX5N_OFF` or `NEX5N_KEYS=0` in `env.txt` turn it off.
- The hook's log is `/tmp/nex5n.log`. `/tmp` is flash, so it's capped at 2000 lines a boot.

libusb-win32 is on `054C:0579`, so the camera doesn't mount as `D:`. Ideas, not promised: set
ISO and white balance from the shelf, tag rolls for the darkroom.

If a session leaves the camera in service mode, `stage1_live.py --leave` brings it back.
To make the camera mount as `D:` again, remove libusb from `0579` (Device Manager → uninstall
device, tick "delete the driver"; or `pnputil /delete-driver`); service mode then needs Zadig again.

## Rules

- Code lives here (`~/Documents/dev/nex5n-film`), never in the second-brain vault, never on OneDrive.
- **Ask the owner first** before: writing Sony's backup properties, tweaks or firmware; installing
  USB drivers (Zadig); system changes (WSL, Windows features).
- **Automode (owner, 2026-12-13):** commit and push to origin after each piece of work without
  asking. Routine camera steps with our own hook run without asking: `--install`, `--reboot`,
  `--roll` and the read-only modes. Ask only when the owner has to press buttons or plug in.
- Never commit firmware, RAW files or prints (`.gitignore` covers them).
- GPL-2.0, as M-Film and the Sony port are: `docker_main.py` imports their server.
- The owner prefers short over wordy.

## Commands

    # presets, from M-Film's source anywhere on disk (pure-data files, nothing else runs)
    py -3.12 -I presets\make_presets.py --mfilm <M-Film folder holding ml-dev>
    # ...or inside the image
    docker run --rm --entrypoint python -v "%CD%\presets:/presets" nex5n-darkroom:1 /presets/make_presets.py

    # the RAW path, without the engine (venv with rawpy, numpy)
    python -I darkroom\tests\check_arw.py <mfilm-sony>\darkroom\app samples\DCIM\100MSDCF\DSC02519.ARW <out dir>

    # the darkroom
    darkroom\Start-Darkroom.bat            # or -Card E:\  -Out <folder>  -Rebuild  -Stop

## Upstream

- M-Film: https://github.com/HNGSeries/mfilm-canon-film-simulation (`PORTING.md`, `FILMS.md`)
- The Sony port, whose darkroom this uses: https://github.com/Perry76/mfilm-sony at `56f4515`
  (`darkroom/`; `mfilm/` is M-Film 0.2.4)
- Darkrooms, HNGSeries' closed desktop app (blocked here by Smart App Control): https://github.com/HNGSeries/Darkrooms-app
- Sony-PMCA-RE, fwtool.py, OpenMemories: https://github.com/ma1co
