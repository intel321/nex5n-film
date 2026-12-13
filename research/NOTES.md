# On-camera research: an M-Film-style film OS on the NEX-5N

**Goal:** the film shelf, roll loading (the camera sets ISO, white balance and style), a frame
counter and a viewfinder HUD on the NEX-5N itself, as M-Film does on a Canon with Magic Lantern.

**Status (2026-12-13):** firmware 1.02 unpacked and inventoried (stage 0). No camera work yet. As far as the search went,
nobody has published custom UI code running on a NEX-5N; the 5N community stops at settings
tweaks. Treat every step as new ground.

## What is known

- **Hardware.** CXD4132 SoC (3× ARM11 MPCore, "Opal"), the same chip as the NEX-5R/5T/6/7, F3,
  3N and RX100 (OpenMemories-Docs `hardware.rst`). Model ID `0x12030023` (fwtool.py `devices.yml`).
- **No camera apps.** The 5N has no PlayMemories Camera Apps, so no Android layer: the route the
  Sony port of M-Film takes (an Android app built on OpenMemories-Framework, installed with
  pmca-console) is closed. The NEX-5R/5T/6 share the chip and have apps (platform 1.1).
- **Firmware.** Latest is 1.02 (Feb 2013: RAW format update, 1/2/3 EV bracketing).
  `research/firmware/Update_NEX5NV102.exe` (git-ignored), sha256
  `dd7f80d0f218c6d8b34d2050cd3006586d5316fa810b42c22eaf843366203273`, from Sony's
  page. CXD4132 firmware is **not signed** (Sony-PMCA-RE: only CXD90045 and CXD90057 are), so in
  principle it can be modified. fwtool.py unpacks CXD4132 "FDAT" updates.
- **Ways in (Sony-PMCA-RE, `pmca-console`):**
  - *updatershell*, supported on CXD4132: the camera reboots into its firmware-update partition and
    runs commands there. The main firmware stays untouched. Commands: `info`, `shell`,
    `push`/`pull`, `bootloader` and `bootrom` dumps, `tweak`, `bk r|w|patch|s|lock|unlock`
    (backup properties). 5N owners use it for clean HDMI and video-limit tweaks (Sony-PMCA-RE issues
    #448, #493, #763). One needed a full genuine battery: the updater wouldn't reboot on a dummy one.
  - *serviceshell*, supported on every model: USB service ("senser") mode, which **runs code on the
    live system**. On Windows it needs libusb-win32 drivers put in with Zadig, twice (in mass
    storage mode, then in service mode). Remove them in Device Manager afterwards to use the camera
    normally.
  - The released `pmca-console.exe` is unsigned, so Smart App Control on this PC will likely block
    it: run it from source with Python instead.
- **No emulator.** OpenMemories-CI runs only CXD4108 cameras (DSC-T100, DSC-G3) in qemu.
  Everything has to be tried on the body.
- **What a port needs** (M-Film `PORTING.md`): M-Film's screens draw into a 720 × 480, 8-bit canvas
  and reach the camera only through `fos_port_*`: time and keys; presenting the canvas with a
  palette; memory; files on the card; camera state (the roll, get/set settings, clock, lens, shot
  detection). On the 5N each of these is an open question:
  - how to draw over Sony's UI (an OSD plane? a framebuffer device?);
  - how to read the buttons, wheel and touch screen;
  - how to set ISO, white balance and Creative Style from code;
  - how to spot a shot (M-Film watches the file number, and the card's DCIM folder could do too).
- **The NEX-5N's RAW** reads fine in the darkroom path (`darkroom/tests/check_arw.py`):
  4920 × 3276 RGGB, black 512, white 16383 (LibRaw's 14-bit scale), as-shot WB.

## Plan, by risk

| Stage | What | Camera? | Risk |
|---|---|---|---|
| 0 | Unpack 1.02 offline. Inventory: kernel version, root filesystem, init scripts, the UI process, device nodes (`/dev/fb*`, display/OSD, input), libraries, the Backup.bin layout. Then Ghidra on the UI binary for key handling and the settings setters. | no | none |
| 1 | Read-only on the camera: `pmca-console info`; updatershell `bootloader`/`bootrom` dumps and `bk r`; serviceshell `shell` → `ps`, `mount`, `ls /dev`, `cat /proc/cpuinfo /proc/bus/input/devices /proc/fb`. Full NAND dump as a backup. | yes | low |
| 2 | Our code in RAM: a tiny static ARM binary (cross-compiled in Docker; ABI from stage 0), pushed and run through serviceshell. Draw a test pattern over the screen, log key events to the card. A power cycle clears it. | yes | low–medium |
| 3 | Make it start by itself: a change to the firmware's startup, repacked and flashed through the updater. **A bad image can brick the camera.** | yes | **high** |
| 4 | The film OS: `fos_port_*` for the 5N, M-Film's screens as they are, settings through the camera's own functions, shots spotted by watching DCIM. | yes | as stage 3 |

**Stage 0: unpacked 2026-12-13, first inventory below.** The unpack, in a throwaway container
(fwtool.py at `cdba742` cloned to `research/tools/fwtool.py`; both folders are git-ignored), from
the repo root:

    docker run --rm -v "%CD%\research\tools\fwtool.py:/fwtool:ro" -v "%CD%\research\firmware\Update_NEX5NV102.exe:/fw/u.exe:ro" -v "%CD%\research\firmware\unpacked:/out" python:3.12-slim-bookworm sh -c "pip install -q pycryptodomex pyyaml && cd /fwtool && python fwtool.py unpack -f /fw/u.exe -o /out"

### Stage 0 findings (firmware 1.02, build `31223_08.2013010901`)

Paths below are under `research/firmware/unpacked/firmware.tar_unpacked/0700_part_image/dev/`.

- **Kernel:** `Linux 2.6.29.6-rt24-alp_nl`, SMP PREEMPT RT, gcc 4.3.3 (Sony CE Linux 6.0.0.4),
  built 9 Jan 2013. It has the input core and **evdev**, so keys and the touch panel are likely
  `/dev/input/event*`. It also has framebuffer notifier hooks (`fb_register_client`), but no
  userland file names `/dev/fb*`.
- **Userland:** 32-bit ARM EABI, dynamically linked against Sony's own libc (`libsonyc.so`,
  interpreter `/lib/libsonyld.so`), not glibc or uClibc. **Our test programs must be static**
  (stage 2). busybox is there.
- **Flash layout** (`0100_config/mount.conf`, `0300_partconf/partinf.conf`): nflasha1 updater (4
  MB), 2 `/setting` (vfat), **3 `/system`: kernel `vmlinux.bin` + `initrd.img` + `av-cam.bin`**,
  4 MPR backup, **5 `/wbi`: a 36 MB warm-boot image**, 7 `/tmp` (vfat, 25 MB), **8 `/usr`: cramfs,
  the main software (42.75 MB)**.
- **Warm boot matters for stage 3.** The camera resumes from a saved RAM image (nflasha5) rather
  than booting cold, and the updater drops it (`updater bin/ud_wbi_drop.elf`) after a flash. A
  change to the startup only takes effect once that image is rebuilt.
- **Startup:** the initrd's `/sbin/init` is a small Sony ELF, not a script and not stripped. It
  mounts, forks, runs `system()` and `execv()`: that is where the main program gets started.
  Disassemble it next. No `inittab` and no rc scripts.
- **The UI:** `/usr/lib/libObj.so` (14 MB; it alone names `/dev/tp`, the touch panel),
  `libmpr.so` (7.5 MB), `viewUnified2–5.so`. The screens are resource files in `/usr/share/app`
  (`master_menu.uxc`, `master_rec.uxc`, `master_wheel.uxc`, `color_skin.uxb`, fonts).
- **Camera settings:** `/usr/scenario/CAMERA_SCN_EE_SET_PRM.so` and `CAMERA_SCN_EE_START_STOP.so`
  look like the calls that set exposure parameters. A candidate for setting ISO, WB and style.
- **Programs in `/usr/bin`:** `bk.elf` (backup properties), `scenario.elf`, `sen.elf`,
  `sndcmd.elf`/`rcvcmd.elf`, `testcmd.elf`, `mpr_monio.elf`, `top`. Worth a look for a
  command interface that already exists.
- **Kernel modules** (initrd `kmod/`): `unidrv1/2`, `mcmn_drv`, `mmc_drv`, `ms_drv`, `hdmi`,
  `accel`, `compass`, the USB gadget set (`usbg_*`). No display driver module: the display is
  built into the kernel or `av-cam.bin`.

**Still open after stage 0:** how the UI draws (no `/dev/fb*` in userland, so maybe Sony's own
graphics driver, `share/grm`); which `/dev/input/event*` is which key. Stage 1's `ls /dev` and
`cat /proc/bus/input/devices` answer both in minutes, faster than reading the binaries.

## Rules

- Stages 1–4 only with the owner's OK, given for that session. Stage 3 also needs stage 2 working,
  a full NAND dump from stage 1, and a recovery path worked out first.
- Never flash modified firmware or write backup properties (`bk w`, `bk patch`, `tweak`) without
  the owner's explicit OK each time.
- Firmware stays out of git (`research/firmware/` is ignored). Don't redistribute Sony's files.
- Log every camera session below: the date, the firmware, what was run, what came back.

## Session log

- **2026-12-12:** started research: confirmed the 5N has no apps (fwtool.py `devices.yml`) but does
  have updatershell and serviceshell. Downloaded firmware 1.02. Unpacking was refused by the auto
  mode classifier, so it's pending.
- **2026-12-13:** the owner allowed the unpack. Unpacked 1.02 offline in Docker; stage 0 inventory
  above. No camera work.
- **2026-12-13, stage 1 (owner's OK):** Sony-PMCA-RE at `a82f5ba`, run from source in a venv
  (`research/tools/.venv`), Windows' own drivers only (`-d native`: no libusb, no Zadig).
  `pmca-console info -d native`: **NEX-5N, firmware 1.00** (not 1.02, the version unpacked here).
  `research/stage1.py` (read-only: properties, a shell batch, boot loader, boot ROM, Backup.bin, the
  whole NAND) stopped at Sony's own pre-check, before any mode switch: **"Firmware update error:
  Low battery"**. The camera stayed in mass storage mode, nothing changed. The updater wants a
  nearly full battery, and the 5N doesn't charge over USB: charge it in the BC-TRW, then run
  `stage1.py` again.

## Sources

- Sony-PMCA-RE: README (the three modes, signed architectures), `pmca/platform/__init__.py` (shell
  commands), issues #448, #493, #763 — https://github.com/ma1co/Sony-PMCA-RE
- fwtool.py and `devices.yml` — https://github.com/ma1co/fwtool.py
- OpenMemories-Docs `hardware.rst`, OpenMemories-CI, OpenMemories-Platform — https://github.com/ma1co
- M-Film `PORTING.md` — https://github.com/HNGSeries/mfilm-canon-film-simulation
- NEX-5N firmware 1.02 notice — https://www.sony.jp/products/overseas/contents/support/info/info_nex-5n_firmware_20130205_e.html
