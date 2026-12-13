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
the camera on USB in mass storage mode, and a charged genuine battery. On the camera, confirm the
firmware-update prompt when it appears.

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

from pmca.commands.usb import updaterShellCommand          # noqa: E402
from pmca.platform.backend.usb import UsbPlatformBackend   # noqa: E402
from pmca.platform.properties import PropertyInterface     # noqa: E402

OUT = os.path.join(HERE, "camera", datetime.date.today().isoformat())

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


def session(device):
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
    updaterShellCommand(model="NEX-5N", driverName="native", complete=session)
    log("finished")
