"""Stage 1: a read-only look inside a NEX-5N, through Sony-PMCA-RE's updater shell.

The camera reboots into its firmware-update mode and runs ma1co's updater shell from RAM; the
camera's firmware is not written (Sony-PMCA-RE README, "Firmware Updater"). This script then only
reads, nothing else:

  - the device properties (model, serial, firmware ...)
  - a batch of Linux commands: kernel, partitions, /dev, input devices, processes
  - the boot loader and the boot ROM
  - the backup data (Backup.bin: the camera's settings and calibration)
  - the whole NAND (/dev/nflasha), a backup to restore from before anything is ever written

It never calls PUSH, tweak, or any bk write or sync. Output goes to research/camera/<date>/,
which is git-ignored: it holds the camera's serial number and Sony's code.

Needs: Sony-PMCA-RE cloned to research/tools/Sony-PMCA-RE, a venv with its requirements,
the camera on USB in mass storage mode, and a fully charged battery (the updater refuses a low one).
When the camera shows Sony's "Resets camera" prompt, press the centre button of the control wheel
(the physical button: the touchscreen's OK does nothing). The screen goes dark and the camera
restarts in update mode. Add --wait when the prompt is already showing from an earlier run.

    research\\tools\\.venv\\Scripts\\python.exe -u research\\stage1.py
"""

import datetime
import hashlib
import io
import os
import socket
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
PMCA = os.path.join(HERE, "tools", "Sony-PMCA-RE")
sys.path.insert(0, PMCA)
os.chdir(PMCA)          # pmca finds updatershell/fdat relative to its own folder

from pmca.commands.usb import importDriver, listDevices, updaterShellCommand   # noqa: E402
from pmca.platform.backend.usb import UsbPlatformBackend   # noqa: E402
from pmca.platform.properties import PropertyInterface     # noqa: E402
from pmca.usb.sony import SonyUpdaterDevice                # noqa: E402

OUT = os.path.join(HERE, "camera", datetime.date.today().isoformat())
WAIT = 180      # seconds to wait for the camera to reach update mode (pmca itself waits 30)
ran = {"session": False}

SHELL_SCRIPT = r"""
for c in 'uname -a' 'cat /proc/version' 'cat /proc/cmdline' 'cat /proc/cpuinfo' 'cat /proc/meminfo' \
         'cat /proc/partitions' 'cat /proc/mounts' 'cat /proc/devices' 'cat /proc/bus/input/devices' \
         'cat /proc/fb' 'cat /proc/modules' 'cat /proc/iomem' 'cat /proc/interrupts' \
         'ls -la /' 'ls -la /dev' 'ls -la /dev/input' 'ls -la /sys/class' 'ls -la /sys/class/graphics' \
         'ls -la /sys/class/input' 'ps' 'df' 'cat /version.txt' 'ls -la /bin /sbin /usr/bin'; do
  echo "### $c"; sh -c "$c" 2>&1
done
echo '### END'
exit
"""


def log(msg):
    print(f"[{time.strftime('%H:%M:%S')}] {msg}", flush=True)


def save(name, data):
    path = os.path.join(OUT, name)
    with open(path, "wb") as f:
        f.write(data)
    log(f"saved {name}: {len(data):,} bytes, sha256 {hashlib.sha256(data).hexdigest()[:16]}")
    return path


def run_shell(backend, script):
    """Sends a script to the camera's shell over a socket pair and returns what it printed."""
    ours, theirs = socket.socketpair()
    out = bytearray()

    def reader():
        while True:
            try:
                d = ours.recv(65536)
            except OSError:
                break
            if not d:
                break
            out.extend(d)

    t = threading.Thread(target=reader, daemon=True)
    t.start()
    ours.sendall(script.encode("latin1"))
    backend.interactiveShell(theirs)        # returns when the shell exits
    ours.close()
    t.join(5)
    return bytes(out)


class Progress(io.RawIOBase):
    def __init__(self, f):
        self.f, self.n, self.last = f, 0, 0
        self.h = hashlib.sha256()

    def write(self, b):
        self.f.write(b)
        self.h.update(b)
        self.n += len(b)
        if self.n - self.last >= 8 << 20:
            self.last = self.n
            log(f"  NAND {self.n / 2**20:.0f} MiB")
        return len(b)


def wait_for_updater(seconds):
    """True once exactly one camera is connected in update mode (USB product 033a/03e2)."""
    end = time.time() + seconds
    with importDriver("native") as driver:
        while time.time() < end:
            try:
                devices = list(listDevices(driver, True))
                if len(devices) == 1 and isinstance(devices[0], SonyUpdaterDevice):
                    return True
            except Exception:
                pass
            time.sleep(1)
    return False


def session(device):
    ran["session"] = True
    log("updater shell is running on the camera")
    backend = UsbPlatformBackend(device)
    backend.start()
    try:
        props = "\n".join(f"{d}: {v}" for _, d, v in PropertyInterface(backend).getProps())
        save("properties.txt", props.encode())
        log("properties:\n" + props)

        save("shell.txt", run_shell(backend, SHELL_SCRIPT))

        for i, data in enumerate(backend.readBootloader()):
            save(f"boot{i + 1}.bin", data)

        f = io.BytesIO()
        backend.readMemory(0xffff0000, 0x6000, f)
        save("bootrom.bin", f.getvalue())

        save("Backup.bin", backend.getBackupData())

        log("reading the whole NAND (/dev/nflasha)...")
        path = os.path.join(OUT, "nflasha.bin")
        with open(path, "wb") as f:
            p = Progress(f)
            backend.readFile("/dev/nflasha", p, lambda size: log(f"  NAND size {size:,} bytes"))
        log(f"saved nflasha.bin: {p.n:,} bytes, sha256 {p.h.hexdigest()}")
        with open(os.path.join(OUT, "SHA256SUMS"), "a") as s:
            s.write(f"{p.h.hexdigest()}  nflasha.bin\n")
    finally:
        backend.stop()
        log("updater shell stopped")


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    log(f"output: {OUT}")
    # --wait: the camera already shows Sony's "Resets camera" prompt from an earlier run, so don't
    # ask it to switch again; just wait for it to arrive in update mode.
    if "--wait" not in sys.argv:
        updaterShellCommand(model="NEX-5N", driverName="native", complete=session)
    if not ran["session"]:
        # pmca gave up after 30 s; the camera may still be waiting for its prompt to be confirmed.
        # Only once it is in update mode is the shell sent: never a second mode switch.
        log(f"still waiting, up to {WAIT} s, for the camera to enter update mode: confirm on its screen")
        if wait_for_updater(WAIT):
            log("camera is in update mode")
            # Right after the camera reappears, Windows may still be setting up the drive, and the
            # first command fails ("A device attached to the system is not functioning"). Retry
            # while the shell hasn't started: nothing has reached the camera by then.
            for attempt in range(1, 6):
                time.sleep(3)
                try:
                    updaterShellCommand(model="NEX-5N", driverName="native", complete=session)
                    break
                except Exception as e:
                    if ran["session"]:
                        raise
                    log(f"attempt {attempt} failed before the shell started: {e}")
        else:
            log("the camera did not enter update mode")
    log("finished" if ran["session"] else "finished without reaching the camera's shell")
