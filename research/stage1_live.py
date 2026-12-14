"""Stage 1, live system: read-only commands on the running NEX-5N software, through Sony-PMCA-RE's
service ("senser") mode.

The updater shell (stage1.py) runs Sony's separate updater system, so it can't see how the camera's
own software draws on the screen or reads the buttons. Service mode relays the live system's
console over USB. This script only reads: the process list, /proc, /dev, and which device files
each process holds open. It never writes files, backup properties or settings.

Windows needs the libusb-win32 driver (Zadig) twice: on the camera in mass storage mode
(USB 054C:0579) before the switch, and on the camera in service mode (054C:02A9 or 0336) after it.
This script switches the camera, then waits up to 5 minutes for the second driver. Output goes to
research/camera/<date>/live.txt (git-ignored).

    research\\tools\\.venv\\Scripts\\python.exe -u research\\stage1_live.py [option]

    (none)    the survey: processes, /proc, /dev, open device files      -> live[-N].txt
    --maps    im.elf's memory map, uio0, /proc/iomem                     -> live-N.txt
    --check   read-only answers for the launch plan (argv, environment,
              process tree, tmpfs, applets, /setting, device nodes)    -> live-N.txt
    --dd      the two screen planes, as hex, with the camera's dd and od -> live-N.txt;
              turn back into bytes with research/od_to_bin.py
    --screen  the planes through service mode's memory read (fails on this camera)
    --leave   take a camera stuck in service mode back to mass storage mode

Afterwards, to use the camera normally again: Device Manager, "libusb-win32 devices", uninstall
the camera's entries with "Delete the driver software" ticked.
"""

import datetime
import os
import socket
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
PMCA = os.path.join(HERE, "tools", "Sony-PMCA-RE")
sys.path.insert(0, PMCA)
os.chdir(PMCA)

from pmca.commands.usb import importDriver, listDevices, senserShellCommand   # noqa: E402
from pmca.platform.backend.senser import SenserPlatformBackend                # noqa: E402
from pmca.usb.sony import SonySenserAuthDevice, SonySenserCamera, SonySenserDevice  # noqa: E402

OUT = os.path.join(HERE, "camera", datetime.date.today().isoformat())
WAIT = 300
ran = {"session": False}

COMMANDS = [
    "echo '### START'",
    "uname -a; cat /proc/cmdline",
    "echo '### mounts'; cat /proc/mounts",
    "echo '### devices'; cat /proc/devices",
    "echo '### input'; cat /proc/bus/input/devices",
    "echo '### fb'; cat /proc/fb",
    "echo '### modules'; cat /proc/modules",
    "echo '### ps'; ps",
    # the camera's BusyBox has no sort, tr or uniq (2026-12-13): plain loops only
    "echo '### open device files per process'",
    "for p in /proc/[0-9]*; do n=$(cat $p/cmdline 2>/dev/null); [ -n \"$n\" ] && { echo \"== ${p#/proc/} $n\"; ls -l $p/fd 2>/dev/null | grep -o '/dev/[^ ]*'; }; done",
    "echo '### libraries of the process that loads libObj'",
    "for p in /proc/[0-9]*; do grep -q libObj $p/maps 2>/dev/null && { echo \"== ${p#/proc/}\"; grep ' r-xp ' $p/maps | grep -o '/[^ ]*$'; }; done",
    "echo '### dmesg (display, input)'; dmesg | grep -i -E 'fb|frame|input|disp|panel|touch|key|grm|osd|lcd'",
    "echo '### dev'; ls -l /dev | grep -v -E 'nflasha|mmc|ram[0-9]|loop|vcs|tty[a-z]'",
    "echo '### dev/input'; ls -l /dev/input",
    "echo '### sys/class'; ls /sys/class; ls /sys/class/graphics /sys/class/input 2>&1",
    "echo '### meminfo'; cat /proc/meminfo",
    "echo '### interrupts'; cat /proc/interrupts",
    "echo '### END'",
]


# --maps: where im.elf's screen planes live. Its threads are separate PIDs sharing one address
# space, so print the maps of the first PID that loads libObj only.
MAPS_COMMANDS = [
    "echo '### START'",
    "echo '### im.elf maps'; f=; for p in /proc/[0-9]*; do [ -z \"$f\" ] && grep -q libObj $p/maps 2>/dev/null && { echo \"== ${p#/proc/}\"; cat $p/maps; f=1; }; done",
    "echo '### uio0'; cat /sys/class/uio/uio0/name; for m in /sys/class/uio/uio0/maps/map*; do echo \"$m addr=$(cat $m/addr) size=$(cat $m/size)\"; done",
    "echo '### iomem'; cat /proc/iomem",
    "echo '### END'",
]


# --screen: read candidate screen buffers out of the camera's physical memory with service mode's
# memory-read command (read only). Addresses from im.elf's /dev/mem mappings (live-3.txt):
# two 614,400-byte blocks back to back = 640 x 480 x 2 bytes, likely a double-buffered OSD plane.
# 64 KB reads timed out on the first piece (2026-12-13): use 4 KB, and the boot ROM (read the same
# way by pmca's own bootrom command, 0x6000 at once) as a known-good test first.
SCREEN_REGIONS = [
    (0xFFFF0000, 0x6000),       # boot ROM: compare with stage 1's bootrom.bin
    (0x85929000, 0x96000),
    (0x859BF000, 0x96000),
]
CHUNK = 0x1000


def read_regions(camera):
    for base, size in SCREEN_REGIONS:
        name = f"mem_{base:08x}_{size:x}.bin"
        step = size if base == 0xFFFF0000 else CHUNK
        with open(os.path.join(OUT, name), "wb") as f:
            for off in range(0, size, step):
                try:
                    f.write(camera.readMemory(base + off, min(step, size - off)))
                except Exception as e:
                    log(f"{name}: read failed at +0x{off:x}: {e!r}; stopping here")
                    return
                f.flush()
        log(f"saved {name}: {size:,} bytes")


# --check: read-only answers the launch plan needs (NOTES, "how im.elf starts"): the exact argv
# and environment of im.elf and bootin, the process tree, tmpfs, the busybox applets (setsid?),
# /setting, the warm-boot and watchdog device nodes. Lists and reads only.
CHECK_COMMANDS = [
    "echo '### START'",
    "echo '### uname, cmdline'; uname -a; cat /proc/cmdline",
    "echo '### filesystems'; cat /proc/filesystems",
    "echo '### busybox applets'; busybox 2>&1 | busybox tail -n 12",
    "echo '### shell'; echo pid $$; cat /proc/$$/stat; cat /proc/$PPID/stat; sh -c \"trap '' HUP; echo trap-ok\"",
    "echo '### process tree (pid comm state ppid)'; for p in /proc/[0-9]*; do busybox cut -d' ' -f1-4 $p/stat 2>/dev/null; done",
    "echo '### im.elf argv and environment'; f=; for p in /proc/[0-9]*; do [ -z \"$f\" ] && grep -q libObj $p/maps 2>/dev/null && { echo \"== ${p#/proc/}\"; busybox od -c $p/cmdline; busybox od -c $p/environ; f=1; }; done",
    "echo '### bootin argv and environment'; for p in /proc/[0-9]*; do grep -q bootin $p/cmdline 2>/dev/null && { echo \"== ${p#/proc/}\"; busybox od -c $p/cmdline; busybox od -c $p/environ; }; done",
    "echo '### mounts, space'; cat /proc/mounts; busybox df",
    "echo '### /setting'; ls -la /setting /setting/mode /setting/sen 2>&1",
    "echo '### LeakTracer'; ls -l /usr/lib/LeakTracer.so 2>&1",
    "echo '### device nodes: boot, warm image, watchdog'; ls -l /dev | busybox grep -i -E 'boot|wbi|warm|snap|wdt|watchdog'; cat /proc/misc",
    "echo '### /proc and /sys'; ls /proc | busybox grep -v -E '^[0-9]+$'; ls /sys /sys/power /sys/module 2>&1; cat /sys/power/state 2>&1",
    "echo '### memory'; cat /proc/meminfo | busybox head -n 6",
    # added after the first --check run (2026-12-13): the warm-boot controls, read only
    "echo '### warm boot'; for f in /sys/power/*; do echo \"$f: $(cat $f 2>&1)\"; done; "
    "for m in warm wbi_cmpr cmpr wdt; do ls /sys/module/$m/parameters 2>/dev/null | while read n; do "
    "echo \"$m.$n = $(cat /sys/module/$m/parameters/$n 2>&1)\"; done; done; ls -l /proc/371/cwd /proc/1/cwd 2>&1",
    "echo '### END'",
]

# --dd: service mode's memory read fails even on the boot ROM (2026-12-13), so read the two
# 640 x 480 x 2 candidate planes with the camera's own tools: `busybox dd` from /dev/mem (it has
# large-file support) printed by `busybox od -X` (lines of repeats collapse to "*"). Read only.
# On this kernel read() of /dev/mem may refuse RAM above mem=80M with "Bad address": a probe
# block goes first, and a plane is dumped only if it reads.
DD_PLANES = [(0x85929000, 150), (0x859BF000, 150)]      # 4 KB blocks
DD_COMMANDS = ["echo '### START'"]
for _base, _n in DD_PLANES:
    _dd = f"busybox dd if=/dev/mem bs=4096 skip={_base // 4096} count={_n}"
    DD_COMMANDS.append(
        f"busybox dd if=/dev/mem of=/dev/null bs=4096 skip={_base // 4096} count=1 && "
        f"{{ echo '### PLANE {_base:08x}'; {_dd} 2>/dev/null | busybox od -X; "
        f"echo '### MD5'; {_dd} 2>/dev/null | busybox md5sum; }}")
DD_COMMANDS.append('echo "### DUMP""DONE"')            # typed as DUMP""DONE, printed as DUMPDONE


def log(msg):
    print(f"[{time.strftime('%H:%M:%S')}] {msg}", flush=True)


def run_terminal(backend, commands, path, timeout=240, end=b"### END", need=2):
    """Types the commands into the camera's console and writes what it prints to path as it comes,
    until ### END. A failure at the end (the 2026-12-13 run lost its output that way) keeps the file."""
    ours, theirs = socket.socketpair()
    out = bytearray()
    done = threading.Event()
    sink = open(path, "wb")

    def talk():
        time.sleep(1)
        for c in commands:
            ours.sendall((c + "\n").encode("latin1"))
            time.sleep(0.5)
        deadline = time.time() + timeout
        ours.settimeout(1)
        while time.time() < deadline:
            try:
                d = ours.recv(65536)
            except socket.timeout:
                if out.count(end) >= need:          # default: once echoed as typed, once printed
                    break
                continue
            except OSError:
                break
            if not d:
                break
            out.extend(d)
            sink.write(d)
            sink.flush()
        done.set()
        ours.close()                                # ends the relay below

    t = threading.Thread(target=talk, daemon=True)
    t.start()
    try:
        backend.interactiveShell(theirs)
    except Exception as e:      # the camera stopped answering after the relay: keep what came
        log(f"console relay ended with an error: {e!r}")
    t.join(5)
    sink.close()
    return bytes(out)


def session(camera):
    ran["session"] = True
    log("service mode: connected to the live system")
    backend = SenserPlatformBackend(camera)
    backend.start()
    if "--screen" in sys.argv:
        read_regions(camera)
        return
    path, n = os.path.join(OUT, "live.txt"), 1
    while os.path.exists(path):                     # keep earlier runs
        n += 1
        path = os.path.join(OUT, f"live-{n}.txt")
    if "--dd" in sys.argv:
        data = run_terminal(backend, DD_COMMANDS, path, timeout=900, end=b"### DUMPDONE", need=1)
    else:
        cmds = MAPS_COMMANDS if "--maps" in sys.argv else CHECK_COMMANDS if "--check" in sys.argv else COMMANDS
        data = run_terminal(backend, cmds, path)
    log(f"saved {os.path.basename(path)}: {len(data):,} bytes" + ("" if data.count(b"### END") >= 2 else " (no END marker: cut short)"))


def wait_for_senser(seconds):
    end = time.time() + seconds
    with importDriver("libusb") as driver:
        while time.time() < deadline:
            try:
                devices = list(listDevices(driver, True))
                if len(devices) == 1 and isinstance(devices[0], SonySenserDevice):
                    return True
            except Exception:
                pass
            time.sleep(2)
    return False


def leave_service():
    """--leave: end a service-mode session whose process died (2026-12-13), with the two steps pmca
    ends every session with: console off, then StopSenser. The camera returns to 054C:0579."""
    with importDriver("libusb") as driver:
        devices = [d for d in listDevices(driver, True) if isinstance(d, SonySenserDevice)]
        if not devices:
            log("no camera in service mode")
            return
        try:
            SonySenserCamera(devices[0]).setTerminalEnable(False)
        except Exception as e:
            log(f"console off failed: {e!r} (going on)")
        SonySenserAuthDevice(devices[0].driver).stop()
        log("StopSenser sent: the camera should be back in mass storage mode")


if __name__ == "__main__":
    if "--leave" in sys.argv:
        leave_service()
        sys.exit()
    os.makedirs(OUT, exist_ok=True)
    log(f"output: {OUT}")
    if "--wait" not in sys.argv:
        senserShellCommand(driverName="libusb", complete=session)
    if not ran["session"]:
        log(f"waiting up to {WAIT} s for the camera in service mode with the libusb driver: "
            "in Zadig, pick the new camera entry (USB ID 054C 02A9 or 0336), libusb-win32, Install/Replace Driver")
        if wait_for_senser(WAIT):
            log("camera found in service mode")
            time.sleep(2)
            senserShellCommand(driverName="libusb", complete=session)
        else:
            log("the camera did not appear in service mode with the libusb driver")
    log("finished" if ran["session"] else "finished without reaching the live system")
