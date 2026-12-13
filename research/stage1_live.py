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

    research\\tools\\.venv\\Scripts\\python.exe -u research\\stage1_live.py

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
from pmca.usb.sony import SonySenserDevice                                    # noqa: E402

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


def log(msg):
    print(f"[{time.strftime('%H:%M:%S')}] {msg}", flush=True)


def run_terminal(backend, commands, path, timeout=240):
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
        end = time.time() + timeout
        ours.settimeout(1)
        while time.time() < end:
            try:
                d = ours.recv(65536)
            except socket.timeout:
                if out.count(b"### END") >= 2:      # once echoed as typed, once printed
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
    path, n = os.path.join(OUT, "live.txt"), 1
    while os.path.exists(path):                     # keep earlier runs
        n += 1
        path = os.path.join(OUT, f"live-{n}.txt")
    data = run_terminal(backend, COMMANDS, path)
    log(f"saved {os.path.basename(path)}: {len(data):,} bytes" + ("" if data.count(b"### END") >= 2 else " (no END marker: cut short)"))


def wait_for_senser(seconds):
    end = time.time() + seconds
    with importDriver("libusb") as driver:
        while time.time() < end:
            try:
                devices = list(listDevices(driver, True))
                if len(devices) == 1 and isinstance(devices[0], SonySenserDevice):
                    return True
            except Exception:
                pass
            time.sleep(2)
    return False


if __name__ == "__main__":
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
