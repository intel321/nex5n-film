# On-camera research: an M-Film-style film OS on the NEX-5N

**Goal:** the film shelf, roll loading (the camera sets ISO, white balance and style), a frame
counter and a viewfinder HUD on the NEX-5N itself, as M-Film does on a Canon with Magic Lantern.

**Status (2026-12-13):** stages 0 and 1 done. Firmware 1.02 unpacked and inventoried. The
owner's camera (firmware 1.00) read through the updater shell, with a full NAND backup, and the live
system read through service mode. The screen is drawn from userspace (`im.elf`: `/dev/mem`,
`/dev/uio0`), not through Linux framebuffer devices. The OSD plane is found and decoded: 640 × 480
RGBA4444 at physical `0x859BF000`, double-buffered with `0x85929000`. A frame is shown by a
message to Sony's display component VDF (`libObj.so` `0x5a1d98`), not a register write. Each
frame is a GRM bitmap, and all 17 `GRM_*` functions can be replaced by a library preloaded into
`im.elf` (Sony's loader supports `LD_PRELOAD`). That is the most promising stage 2 path. As far as the search went,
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

### Stage 1 findings (2026-12-13, the owner's camera, firmware 1.00)

Read through the updater shell by `research/stage1.py`; the dumps are in `research/camera/2026-12-13/`
(git-ignored: they hold the serial number and Sony's code).

- **A full backup exists.** `nflasha.bin`, the whole NAND, 134,086,656 bytes, sha256
  `b9385c41f62de71f61bf686073665deb62b66b0498d81f268262bea266e51e71`. fwtool unpacks it: partitions
  1 (updater), 2 (`/setting`), 3 (kernel, initrd, `av-cam.bin`), 4, 5 (warm-boot image), 7, 8
  (`/usr`). Also `Backup.bin` (settings and calibration, 499,055 bytes), `boot1.bin` (boot
  loader), `bootrom.bin`.
- **Installed firmware:** 1.00, kernel built 16 Jul 2011, initrd `31223_03.2011071602`. Its `/usr`
  has the same 328 files as 1.02's, so the stage 0 inventory holds.
- **The updater shell runs Sony's updater, not the camera's system.** It is its own Linux (kernel
  #8, 15 Jun 2011, BusyBox 1.13.4 ash) from nflasha1, 39 MB of RAM visible, with only `/setting`
  mounted. So its `/dev` and `/proc` describe the updater. Its root filesystem has static nodes
  `/dev/fb0`, `/dev/fb1` and `/dev/input/event0–2`, but no framebuffer or input driver is loaded
  there (no `/proc/fb`, no `/sys/class/graphics`, `/sys/class/input` empty).
- **The camera's own kernel (1.00) has no framebuffer driver** (no fb strings at all) and no
  keypad or touch driver: only the evdev core. No program in `/usr` or the initrd opens
  `/dev/fb*` or `/dev/input/*`. **So Sony's UI does not draw or read keys through standard Linux.**
  The likely path: the UI libraries (`libObj.so`, `viewUnified*.so`, `share/grm`) talk to
  `av-cam.bin` (5.5 MB, probably the real-time system that runs the display, the sensor and the
  buttons) through Sony's devices, `/dev/uipc` and `/dev/stream` (major 249), provided by the
  `unidrv1`/`unidrv2` modules. Stage 2 has to use Sony's own drawing calls, not a framebuffer.
- **Hardware:** 3 ARMv6 cores ("ARMv6-compatible processor rev 5", CPU part 0xb02 = ARM11
  MPCore), 512 MB RAM (`mem=512M@0x80000000`, with 448 MB reserved at 0x84000000, likely for
  `av-cam.bin` and image buffers), console on `ttyAM0` at 115200 (`console=ttyAM0,115200n8`).

### Stage 1, live system (2026-12-13, service mode)

Read by `research/stage1_live.py` through Sony-PMCA-RE's service mode, with the libusb-win32 driver
(Zadig 2.9) on the camera in mass storage mode (`054C:0579`) and in service mode (`054C:0336`).
Output: `research/camera/2026-12-13/live.txt`, `live-2.txt`. The console is BusyBox ash in
`/usr/share/app`, with **no `sort`, `tr` or `uniq`**.

- **The running kernel** is 1.00's (#1, 16 Jul 2011). Root is axfs, `/usr` is nflasha8 mounted
  **ext2** read-only, and `/system` is nflasha3 as vfat. Kernel command line: **`mem=80M`**, so Linux
  gets 80 MB of the 512 MB, plus warm-boot settings (`warm.mode=2`, `wbimem=` regions,
  `cmpr.path=/system/sabin/ssboot.bin`).
- **Memory is tight:** MemTotal 56 MB, **MemFree 0.7 MB** with the camera idle on USB. Anything
  we run on the camera must be small.
- **No Linux display or input devices are in use**, confirmed on the live system:
  `/proc/bus/input/devices` and `/sys/class/input` are empty, there is no `/proc/fb` and no
  `/sys/class/graphics`, and no fb major in `/proc/devices`. `fb0`, `fb1` and `event0–2` are unused
  nodes.
- **The camera software is one program, `/usr/bin/im.elf`**, with ~120 tasks (Sony's pthreads give
  each thread its own PID). Its threads name the job: input `I-InputMain`, `I-InputRecv`,
  `I-InputEvent`, `I-InputRepeat`; touch panel `I-TpMain`, `I-TpRecv`; display `ObjDisplay`,
  `ObjRenderer`, `grm_gpe`, `grm_infra`, `uxengine_res1`; the app `Appframework`; plus
  `uipc_proxy_*` and `i2c_uipc`. Also running: `bootin.elf`.
- **What `im.elf` holds open:** `/dev/mem` (physical memory), `/dev/uio0` (a userspace driver; in
  the updater, `uio_pdrv.0` is at `0xf5060000`, next to the `gpe` interrupt), `/dev/uipc`,
  `/dev/stream`, `/dev/stream2`, `/dev/hdmi`, `/dev/cec`, `/dev/cnflasha4`, `/dev/mmca`, and the USB
  gadget nodes. **So the screen is most likely drawn from userspace:** the GPE graphics engine through
  `uio0`, into planes in physical memory mapped through `/dev/mem`. Keys and touch arrive as uipc
  messages from the other system (`av-cam.bin`).
- **Its 66 mappings include** `libObj.so`, `libosal_uipc.so`, `libosal_utm.so`, `libMWF.so`,
  `libmpr.so`, `viewUnified6.so`, `dataflowInfraFramework.so`, and screen resources such as
  `viewStlRecClassic.uxc` (the still-shooting screen), `master_rec.uxc`, `image_cmn.uxc` and
  `image_skin1.uxc`.

### Stage 1, the screen plane (2026-12-13, service mode, read only)

- **`stage1_live.py --maps`** (`live-3.txt`): `im.elf` maps 37 pieces of `/dev/mem`. Registers:
  `0xf5000000`, `0xf5060000` (`gpe`, also through `uio0`, 64 KB) and `0xf3804000`. RAM inside
  Linux's 80 MB (`0x82d90000`–`0x83080000`, probably driver buffers) and above it
  (`0x85581000`–`0x85f60000`). Two pieces are **614,400 bytes, back to back, at `0x85929000` and
  `0x859BF000`**: 640 × 480 × 2 bytes each. Others: `0x85581000` (3 MB), `0x85881000` (640 KB),
  `0x82df9000` (496 KB, mapped twice), `0x85b47000` (400 KB, mapped four times).
- **Service mode's memory read** (pmca `readMemory`, command `0xff03`) times out on every address,
  the boot ROM included: it doesn't work on this camera.
- **`stage1_live.py --dd`** (`live-4.txt`) reads the planes with the camera's own tools instead:
  `busybox dd` from `/dev/mem` (`read()` works above `mem=80M`), printed with `busybox od -X`, whose
  repeated lines collapse to `*`, so 1.2 MB comes out as 170 KB of text. `research/od_to_bin.py` turns
  that back into bytes and PNGs (`research/camera/2026-12-13/screen/`).
- **Result: `0x859BF000` is the screen as it was shown.** It is 640 × 480 **RGBA4444**: 16-bit
  little-endian words, red in the top 4 bits and alpha in the bottom 4. It shows the "USB Mode /
  Mass Storage" screen with the battery level, plus shooting-screen icons (D-R OFF, ISO, help) left
  in its transparent part. `0x85929000` was all zero: the other buffer. Transparent pixels must show
  a separate live-view plane underneath. The camera's md5 matched the blank plane, but not the
  shown one, which was redrawn between the dump and the md5.

**What it means for stage 2:** a film UI can draw the way `im.elf` does: 640 × 480 RGBA4444 into an
OSD plane, through `/dev/mem`. To work out before writing anything:
- which buffer is shown, and how `im.elf` flips between them (a display register, likely in the
  `0xf5000000`, `0xf5060000` or `0xf3804000` pages);
- whether the hardware has a spare layer, so we don't fight `im.elf`'s redraws.

Do that offline: Ghidra on `libObj.so` and the `grm` libraries. Don't read the registers live: a
read can have side effects.

### Stage 2 groundwork: how a frame gets on screen (offline, 2026-12-13, firmware 1.00)

Read from the NAND dump's `/usr` with the tools in `research/re/` (below).

- **`share/grm/fbScreenMode.bin`** lists screen modes. Each has two layer records, and each record
  holds 640 × 480, a stride of 640, a format code (2 or 1) and flags. These are the two buffers.
- **`libObj.so` maps three register blocks itself**, in a function at `0x5aed00`: it opens
  `/dev/mem` (`O_RDWR|O_SYNC`) and maps `gpe_regbase` = `0xf5060000` (4 KB, the 2D graphics engine,
  also `uio0`), `htp_regbase` = `0xf5000000` (4 KB) and `aic_regbase` = `0xf3804000` (8 KB). The
  small functions after it set GPE registers and spin on busy bits: **GPE draws into the planes.**
- **Showing a plane is a message, not a register write.** `libObj.so` fills in a
  `C_DataflowInfra_Entry_OsdImageSize` from `dataflowInfraFramework.so` (`SetData_Address`,
  `SizeH/V`, `Target_OffsetH/V`, `Target_SizeH/V`). It sends it through Sony's dataflow framework,
  over "OSD pins" (`PIN_OSD`, `PIN_INOUT`), to the display component `INFRA_VDF`. Related commands in
  `libObj.so`: `ExecCommandSetOsdOnOff`, `SetOsdMix`, `SetOsdArea…`, `VdfSetOsdLayout` and
  `WriteOsdDataMemHandle`.
- **The function at `0x5a1d98`** builds that message from (address, width, height, offset x/y, target
  width/height). It is called only from `0x5a24d0`, which passes its own arguments on. The chain
  above that goes through C++ virtual calls, so plain call scans stop there: it needs Ghidra.
- **How imports are called:** PLT entries are 16 bytes (Thumb `bx pc; nop`, then three ARM
  instructions). Thumb code reaches them through a table of ARM `b` veneers. For example,
  `blx 0x5a4488` → `b 0xe7cfc` = `SetData_Address@plt`.

**Stage 2 options, from here:**
1. **Draw into the shown plane between `im.elf`'s redraws.** This is the simplest: our own small
   program, through `/dev/mem`. But `im.elf` overwrites it whenever it redraws, and we must know
   which buffer is shown.
2. **Send our own OSD messages to VDF**, perhaps into a spare OSD area with `SetOsdArea…`/`SetOsdMix`.
   This is clean but needs Sony's dataflow/uipc protocol from outside `im.elf`.
3. **Run inside `im.elf`:** restart it from the service shell with our library preloaded (RAM only;
   a power cycle undoes it), and hook `0x5a1d98` to blend our layer into each frame just before it's
   shown. This gives the most control. Restarting the camera program is a risk to weigh with the
   owner first.

### Stage 2 groundwork, Ghidra (offline, 2026-12-13)

Ghidra 12.2 headless in Docker (`research/re/ghidra/`). Analysis of `libObj.so` takes ~20 min; the
project is saved in `research/tools/ghidra-proj` and the report in
`research/camera/2026-12-13/ghidra/trace1.txt` (both git-ignored: decompiled Sony code).

- **A frame is a GRM bitmap.** `FUN_0059edc2` shows a frame. It takes the bitmap at `this+0x2c` and
  calls `GRM_bitmapGetPhysicalAddress` and `GRM_bitmapGetRowPixelCount`. It passes the address and
  sizes through `0x5a17dc` → `0x5a24d0` → `0x5a1d98`, which builds the `OsdImageSize` message for
  VDF. Other senders: `0x5a29c0`, `0x5ad024`, and a dispatcher at `0x5a3e74`. The renderer's
  `ExecCommandSetOsdArea…` handlers are a separate group around `0x1b1692`–`0x1b5f16`.
- **GRM is a small exported API in `libObj.so`** (17 functions): `GRM_bitmapCreate`,
  `…CreateComposite`, `…GetPhysicalAddress`, `…GetRowPixelCount`, `…GetSubRectangle`,
  `…WriteLockBits` and `…WriteUnlockBits`; `GRM_screenGetOnBitmap` (the bitmap on screen);
  `GRM_gpermFillrect` and `GRM_gpermRectblit` (the GPE engine); and `GRM_fbrm…YUV`.
- **Each of the 17 is called through `libObj.so`'s PLT**, its calls to itself included (all have
  `JUMP_SLOT` relocations), and there is no `DT_SYMBOLIC`. So a library preloaded into `im.elf` can
  replace any of them. It can call the original through `dlsym`, and can draw with Sony's own
  calls.
- **Preloading is supported.** Sony's loader `/lib/sonyld.so` reads `LD_PRELOAD`,
  `LD_LIBRARY_PATH`, `LD_BIND_NOW` and `LD_DEBUG`. The launcher `/usr/bin/bootin.elf` already has
  a LeakTracer mode that starts `im.elf` with `LD_PRELOAD=/usr/lib/LeakTracer.so`, and a gdb mode.
  The mode comes from `/setting/mode/dmode`, which is on flash: **changing it is a lasting write
  (owner's OK; stage 3 territory).** `im.elf` runs as roughly `im.elf debug <targets sgrulia>
  lazy-global`; the exact argument split was lost in the console capture.

**So option 3 is concrete:** a small ARM library preloaded into `im.elf` that wraps
`GRM_bitmapGetPhysicalAddress`. `im.elf` calls it for each frame just before showing it, and the
wrapper can draw the film UI into that bitmap first (`GRM_bitmapWriteLockBits`, or GPE
`GRM_gpermRectblit`), then return the real address. To work out first:
1. how to start `im.elf` with our `LD_PRELOAD` without a lasting change. `im.elf` serves the
   service-mode console itself, so restarting it from there drops the USB session;
2. the bitmap structure and pixel format through GRM's own calls;
3. a toolchain whose output loads under Sony's libc (`libsonyc`, ARMv6, EABI): build with
   `-nostdlib` against the camera's own `.so` files.

**Tools (`research/re/`, run in Docker).** Ghidra: `docker build -t nex5n-ghidra:12.2
research/re/ghidra` (Ghidra 12.2, checked against the release's SHA-256, on JDK 25). Then run
`analyzeHeadless` with `-loader ElfLoader -loader-imagebase 0`, so Ghidra's addresses match
readelf's. Use `-preScript FastAnalysis.java`, then `-postScript Trace.java <out> <depth>
<hex address | str:text>…`; the full command is in the 2026-12-13 session log. To reuse the saved
project without analysing again: `-process libObj.so -noanalysis`. `docker build -t nex5n-re:1
research/re` builds an image with binutils for ARM, pyelftools and capstone. Then:
- `xref.py <elf> <hex>…`: code that loads a constant from a literal pool;
- `dis.py <elf> <start> <end>`: Thumb disassembly, labelled with literals, strings and PLT names;
- `callers.py <elf> <name part>`: calls to an import, through PLT stubs and veneers;
- `bl_to.py <elf> <hex>…`: direct calls to an address.

Mount the libraries read-only, e.g.
`docker run --rm -v "<dump>\nflasha8_unpacked_unpacked\lib:/lib_cam:ro" -v "%CD%\research\re:/re:ro" nex5n-re:1 python -I /re/dis.py /lib_cam/libObj.so 5a1d98 5a1e40`.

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
- **2026-12-13, stage 1 done:** at 100% battery the check passed. The camera showed Sony's
  **"Resets camera"** prompt: it wants the **centre button of the control wheel** (the touchscreen's
  OK does nothing), and pmca's 30 s wait ran out first, so `stage1.py` now waits 3 minutes and has
  `--wait` for a prompt already showing. Right after the camera came back in update mode (USB
  `054C:03E2`), the first command failed ("A device attached to the system is not functioning"):
  Windows was still setting up the drive. The script now waits 3 s and retries. Then everything
  read in about a minute (the NAND at ~2.3 MB/s), the shell exited, and the camera restarted
  normally (`054C:0579`). Findings above.
- **2026-12-13, live system (owner's OK for Zadig):** Zadig 2.9 (signed by Akeo Consulting) put
  libusb-win32 on `054C:0579`, then on `054C:0336` after the switch. First run: the commands ran,
  but disabling the console at the end got no answer, the script crashed, and the output was lost.
  pmca's cleanup took the camera out of service mode and it dropped off USB; the owner turned it
  back on. `stage1_live.py` now writes output as it arrives and logs a failure at the end instead
  of crashing. Runs 2 and 3 were clean, and the camera went back to `054C:0579` each time. Run 2's
  per-process loop needed `sort`/`tr`, which the camera lacks; run 3 used plain loops.
- **2026-12-13, the screen plane (owner: "run the next step"):** `--maps` ran clean. `--screen`
  (service mode's memory read) timed out twice, on the boot ROM too, and each time the camera went
  back to `054C:0579` by itself. `--dd` read both planes. Its console reader then died when the
  output went quiet (a name clash: `end` was both the end marker and the deadline; now fixed), so
  the process was stopped. The camera, left in service mode, was brought back with pmca's own two
  exit steps (console off, StopSenser), now `stage1_live.py --leave`. Note: the live system's
  BusyBox (1.13.4, in `initrd.img` on nflasha3) has `sort`, `dd`, `od` and `gzip`, but `/bin` has
  no links for most of them: call them as `busybox <name>`.
- **2026-12-13, offline, Ghidra:** no camera. The first run failed: Ghidra 12.2 needs JDK 25. On
  JDK 25 it imported and analysed `libObj.so` in ~20 min (8 CPUs, ~1.5 GB), with harmless
  `VarnodeContext` errors, then ran `Trace.java`. The command, from the repo root:
  `docker run --rm -v "<dump>\nflasha8_unpacked_unpacked\lib:/lib_cam:ro" -v
  "%CD%\research\re\ghidra:/scripts:ro" -v "%CD%\research\tools\ghidra-proj:/proj" -v
  "%CD%\research\camera\2026-12-13\ghidra:/out" nex5n-ghidra:12.2 /proj nex5n -import
  /lib_cam/libObj.so -loader ElfLoader -loader-imagebase 0 -scriptPath /scripts -preScript
  FastAnalysis.java -postScript Trace.java /out/trace1.txt 3 5a24d0 5a1d98
  str:ExecCommandSetOsdArea -max-cpu 8`.
- **2026-12-13, Windows driver:** at the owner's request, the libusb-win32 driver came off the camera
  in mass storage mode (the owner removed the device and its package in Device Manager), and the
  camera mounts as `D:` again. The service-mode device (`054C:0336`) was removed too. Its package
  `oem150.inf` (`sony_usb_device.inf`, libwdi) is still in the driver store, because the second
  admin prompt was cancelled. It only binds in service mode. To delete it, from an admin
  terminal: `pnputil /delete-driver oem150.inf /uninstall /force` (this pnputil wants `/`
  switches, not `--`). The next service-mode session needs Zadig on `054C:0579` again.

## Sources

- Sony-PMCA-RE: README (the three modes, signed architectures), `pmca/platform/__init__.py` (shell
  commands), issues #448, #493, #763 — https://github.com/ma1co/Sony-PMCA-RE
- fwtool.py and `devices.yml` — https://github.com/ma1co/fwtool.py
- OpenMemories-Docs `hardware.rst`, OpenMemories-CI, OpenMemories-Platform — https://github.com/ma1co
- M-Film `PORTING.md` — https://github.com/HNGSeries/mfilm-canon-film-simulation
- NEX-5N firmware 1.02 notice — https://www.sony.jp/products/overseas/contents/support/info/info_nex-5n_firmware_20130205_e.html
