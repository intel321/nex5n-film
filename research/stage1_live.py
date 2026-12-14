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
    --install     WRITES the hook to /setting (owner's OK each time)    -> live-N.txt
                  (+ --probe: also the once-per-shot probe, research/hook/probe;
                  without it the probe is removed; --keyprobe: the key probe,
                  research/hook/keyprobe, likewise). Creates the roll file
                  /setting/nex5n.roll (PORTRA 400, 36) if there is none
    --status  read only, quick: the roll file and the hook's last lines     -> live-N.txt
    --keys / --setlog  read only: the key / settings probe's lines this boot -> live-N.txt
    --roll "FILM" [N]  WRITES: loads a new roll, frame 0 of N (default 36);
                  the hook takes it at the next photo                   -> live-N.txt
    --uninstall   WRITES: removes dmode, env.txt and the hook           -> live-N.txt
    --drop        WRITES: drops the warm-boot snapshot, then holds the
                  session open until the battery is pulled (cold boot)  -> live-N.txt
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
    "echo '### kernel log: snapshot, start'; dmesg | busybox grep -i -E 'wbi|warm|resume|Linux version|nex5n' | busybox tail -n 12",
    "echo '### uptime, boot profile'; cat /proc/uptime; cat /proc/snsc_boot_time 2>&1 | busybox tail -n 25",
    "echo '### echo escapes (the install sends files this way)'; echo -n -e 'A\\0101\\0000\\0377\\0047Z' | busybox od -c",
    "echo '### nex5n hook'; ls -l /setting/env.txt /setting/nex5n.so /setting/nex5n.arm /setting/nex5n.roll /setting/mode 2>&1; cat /setting/nex5n.roll 2>&1; "
    "cat /setting/env.txt 2>&1; cat /tmp/nex5n.log 2>&1; for p in /proc/[0-9]*; do grep -q nex5n $p/maps 2>/dev/null && echo \"mapped in ${p#/proc/} $(cat $p/cmdline | busybox head -c 40)\"; done",
    # added after the first --check run (2026-12-13): the warm-boot controls, read only
    "echo '### warm boot'; for f in /sys/power/*; do echo \"$f: $(cat $f 2>&1)\"; done; "
    "for m in warm wbi_cmpr cmpr wdt; do ls /sys/module/$m/parameters 2>/dev/null | while read n; do "
    "echo \"$m.$n = $(cat /sys/module/$m/parameters/$n 2>&1)\"; done; done; ls -l /proc/371/cwd /proc/1/cwd 2>&1",
    "echo '### END'",
]

# --install (owner's OK, 2026-12-13; launch option B in NOTES): writes the hook to the settings
# partition. The library goes over the console as `echo -e` octal escapes into /tmp, and every
# step only runs if the one before it worked: md5 check; the camera's own loader loads it into a
# real program (/bin/busybox) and the hook prints its load line; copy to /setting and md5 again;
# env.txt; the one-shot arm file; dmode ("3", the normal mode) LAST, since only dmode makes init
# read env.txt. Nothing else is touched. --uninstall removes dmode first, then the rest.
BUILD = os.path.join(os.path.dirname(os.path.abspath(__file__)), "tools", "build")
HOOK_LIB = os.path.join(BUILD, "hook", "libnex5nhook.stripped.so")
PROBE_LIB = os.path.join(BUILD, "probe", "libnex5nprobe.stripped.so")
KEYPROBE_LIB = os.path.join(BUILD, "keyprobe", "libnex5nkeyprobe.stripped.so")
SETPROBE_LIB = os.path.join(BUILD, "setprobe", "libnex5nsetprobe.stripped.so")
# --probe adds the once-per-shot probe (research/hook/probe); init splits env.txt on whitespace, so
# the two libraries are joined with ':' (Sony's NetBSD loader takes ':' or ' ', checked under qemu)
WITH_PROBE = "--probe" in sys.argv
WITH_KEYPROBE = "--keyprobe" in sys.argv          # the key probe, research/hook/keyprobe
WITH_SETPROBE = "--setprobe" in sys.argv          # the settings probe, research/hook/setprobe
HOOK_FILES = ([(HOOK_LIB, "nex5n", "nex5n. load")] + ([(PROBE_LIB, "nex5p", "shot. load")] if WITH_PROBE else []) +
              ([(KEYPROBE_LIB, "nex5k", "key. load")] if WITH_KEYPROBE else []) +
              ([(SETPROBE_LIB, "nex5s", "set. load")] if WITH_SETPROBE else []))
PROBE_LOG = "/tmp/nex5n-set.log" if WITH_SETPROBE else "/tmp/nex5n-keys.log"
HOOK_ENV = ("LD_PRELOAD=" + ":".join(f"/setting/{name}.so" for _, name, _ in HOOK_FILES) +
            " NEX5N_ARM=/setting/nex5n.arm NEX5N_LOG=/tmp/nex5n.log NEX5N_ROLL=/setting/nex5n.roll" +
            (" NEX5N_PROBE_MAX=20" if WITH_PROBE else "") +
            (f" NEX5N_PROBE_LOG={PROBE_LOG}" if WITH_KEYPROBE or WITH_SETPROBE else ""))   # its own 2000-line cap


def roll_line(frame, frames, key, film):
    """The roll file's content without its newline: "frame roll lastkey FILM", padded to 63
    characters (echo adds the 64th, the newline). The hook rewrites those 64 bytes in place after
    each photo and never creates or resizes the file (research/hook/nex5n_hook.c, NEX5N_ROLL)."""
    film = " ".join(film.upper().split())
    if not film or len(film) > 23 or any(c not in "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 .+-" for c in film):
        sys.exit(f"film name {film!r}: 1-23 characters, letters, digits, space . + -")
    if not 1 <= frames <= 999:
        sys.exit(f"frames {frames}: 1-999")
    return f"{frame} {frames} {key} {film}".ljust(63)


# --status: read only, a few seconds: the roll and what the hook last logged
STATUS_COMMANDS = [
    "echo '### START'",
    "echo '### roll'; cat /setting/nex5n.roll; cat /proc/uptime",
    "echo '### hook log'; busybox grep -E 'load|photo|roll|re-armed' /tmp/nex5n.log | busybox tail -n 12",
    "echo '### key log lines'; busybox grep -c '^' /tmp/nex5n-keys.log; busybox grep -c 'ev=0x15' /tmp/nex5n-keys.log; busybox grep 'log full' /tmp/nex5n-keys.log",
    "echo '### key log'; busybox grep -v -E ' real | load ' /tmp/nex5n-keys.log | busybox tail -n 60",
    "echo '### END'",
]


# --keys / --setlog: read only, the key or settings probe's lines from this boot (after its last
# load line), without the idle noise (0x11012006, 0x1101400x)
_PL, _PM = ("/tmp/nex5n-set.log", "set. load") if "--setlog" in sys.argv else ("/tmp/nex5n-keys.log", "key. load")
KEYS_COMMANDS = [
    "echo '### START'",
    f"F={_PL}; N=$(busybox grep -n '{_PM}' $F | busybox tail -n 1 | busybox cut -d: -f1); "
    "echo \"### probe lines from $N\"; busybox tail -n +$N $F | busybox grep -v -E 'ev=0x1101(2006|400)| real '",
    "echo '### END'",
]


def roll_commands():
    i = sys.argv.index("--roll")
    film = sys.argv[i + 1] if len(sys.argv) > i + 1 else ""
    frames = int(sys.argv[i + 2]) if len(sys.argv) > i + 2 and sys.argv[i + 2].isdigit() else 36
    line = roll_line(0, frames, -1, film)
    log(f"roll: {line.rstrip()!r} -> /setting/nex5n.roll")
    return [
        "echo '### START'",
        "echo '### roll before'; cat /setting/nex5n.roll; busybox grep -E 'photo|roll' /tmp/nex5n.log | busybox tail -n 5",
        f"echo '{line}' > /setting/nex5n.roll && echo STEP-ROLL-OK || echo STEP-ROLL-FAILED; "
        "busybox od -c /setting/nex5n.roll | busybox tail -n 2",
        "echo '### END'",
    ]
SAFE = set(b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789")


def echo_script(data, width=900):
    """Lines of `echo -n -e '...'` that print data: printable ASCII as is, the rest (and ', \\, a
    leading -) as \\0ooo octal, which the camera's echo -e decodes (checked live 2026-12-13)."""
    lines, cur = [], ""
    for b in data:
        raw = 0x20 <= b <= 0x7E and b not in (0x27, 0x5C) and not (b == 0x2D and not cur)
        cur += chr(b) if raw else "\\0%03o" % b
        if len(cur) >= width:
            lines.append(f"echo -n -e '{cur}'")
            cur = ""
    if cur:
        lines.append(f"echo -n -e '{cur}'")
    return lines


def install_commands():
    import gzip
    import hashlib
    cmds = ["echo '### START'", "cd /tmp"]
    guards, copies = [], []
    for path, name, marker in HOOK_FILES:
        data = open(path, "rb").read()
        md5 = hashlib.md5(data).hexdigest()
        gz = gzip.compress(data, 9, mtime=0)
        body = echo_script(gz)
        log(f"install: {os.path.basename(path)} -> /setting/{name}.so, {len(data):,} bytes, md5 {md5}; "
            f"gzip {len(gz):,} bytes, sent as {sum(map(len, body)):,} characters in {len(body)} lines")
        part = f"/tmp/{name}.part"
        m = lambda f, md5=md5: f'[ "$(busybox md5sum {f} | busybox cut -c1-32)" = "{md5}" ]'
        # gzip plus cat (no shell line editing) keeps the send to ~20 s; the camera has no stty,
        # so echo stays on. The decoder lines are under 1,000 characters (see below).
        cmds += [
            # the console holds 4 KB of unread input: lines typed while the camera still decodes
            # the file before were dropped (2026-12-13, a bell for each lost character). So wait
            # until the shell has reached this line: '### ready'' x' prints "### ready x", which
            # the typed line doesn't contain.
            f"rm -f {part} /tmp/{name}.gz /tmp/{name}.sh; echo '### sending {name}'; echo '### ready'' {name}'; cat > /tmp/{name}.sh",
            ("wait", f"### ready {name}"),
            *body,
            "\x04",                                        # Ctrl-D at a line start: cat ends
            f"sh /tmp/{name}.sh > /tmp/{name}.gz; busybox gunzip -c /tmp/{name}.gz > {part}; "
            f"rm -f /tmp/{name}.sh /tmp/{name}.gz; ls -l {part}; busybox md5sum {part}",
        ]
        guards.append(f"{m(part)} && echo STEP-MD5-OK-{name} && "
                      f"LD_PRELOAD={part} NEX5N_LOG=- NEX5N_PROBE_LOG=- /bin/busybox true 2>&1 | busybox grep '{marker}' && echo STEP-LOAD-OK-{name}")
        # a running im.elf may have the old library mapped: copy beside it and rename over it, so
        # the old file lives on for that process (overwriting in place would change its code)
        copies.append(f"busybox cp {part} /setting/{name}.new && busybox mv /setting/{name}.new /setting/{name}.so && "
                      f"{m(f'/setting/{name}.so')} && echo STEP-COPY-OK-{name}")
    # Lines stay well under 1,000 characters: the console cut a 1,221-character line (2026-12-13),
    # so a Ctrl-D landed mid-line and cat never ended. Each step is its own short line, guarded by
    # a marker file the step before leaves.
    cmds += ["echo '### decoded'' all'", ("wait", "### decoded all"),
             "echo '### checks and install'; rm -f /tmp/nex5n.ok*"]
    # the roll file is created here, once (a reinstall keeps the roll), and only ever rewritten in
    # place by the hook. Without --probe the probe goes.
    steps = guards + copies + [
        f"{{ [ -e /setting/nex5n.roll ] || echo '{roll_line(0, 36, -1, 'PORTRA 400')}' > /setting/nex5n.roll; }} && "
        + ("" if WITH_PROBE else "rm -f /setting/nex5p.so && ") + ("" if WITH_KEYPROBE else "rm -f /setting/nex5k.so && ") + ("" if WITH_SETPROBE else "rm -f /setting/nex5s.so && ")
        + "echo STEP-ROLL-OK",
        f"echo '{HOOK_ENV}' > /setting/env.txt && echo -n 1 > /setting/nex5n.arm && "
        "echo -n 3 > /setting/mode/dmode && echo STEP-INSTALL-OK"]
    for i, step in enumerate(steps):
        need = f"[ -e /tmp/nex5n.ok{i - 1} ] && " if i else ""
        line = f"{need}{step} && touch /tmp/nex5n.ok{i} || echo STEP-FAILED-{i}"
        assert len(line) < 700, len(line)
        cmds.append(line)
    cmds += [
        "rm -f /tmp/nex5n.ok* " + " ".join(f"/tmp/{name}.part" for _, name, _ in HOOK_FILES) + "; "
        "ls -l /setting/nex5n.so /setting/nex5p.so /setting/nex5k.so /setting/nex5s.so /setting/nex5n.arm /setting/nex5n.roll /setting/env.txt /setting/mode; "
        "cat /setting/env.txt /setting/nex5n.roll; busybox od -c /setting/mode/dmode",
        "echo '### END'",
    ]
    return cmds


# --drop (owner's OK, 2026-12-13): a battery pull resumed a RAM snapshot taken at the start of an
# earlier service session, so env.txt never ran. `echo 1 > /sys/power/image_drop` calls the
# kernel's wbi_drop() (its store handler accepts only "1"; disassembled from the 1.02 kernel), which
# invalidates the snapshot's header as Sony's updater does after a flash: the next boot is cold.
# The session then stays open (nothing can make a new snapshot in between) until the battery is
# pulled, which ends it.
DROP_COMMANDS = [
    "echo '### START'",
    "echo '### before'; cat /proc/uptime; dmesg | busybox grep -i -E 'wbi|warm' | busybox tail -n 4; "
    "ls -l /setting/nex5n.arm /setting/env.txt /setting/mode/dmode",
    "echo '### drop'; echo 1 > /sys/power/image_drop && echo STEP-DROP-OK || echo STEP-DROP-FAILED; "
    "dmesg | busybox tail -n 4",
    "echo '### HOLD''ING: pull the battery now'",
]

# --reboot (owner's OK for the cold-boot step, 2026-12-13): the drop plus a battery pull still
# resumed the same snapshot (kernel time 8589 s both times), so the drop seems to need a software
# restart to count. Drops, syncs and restarts the kernel (busybox reboot -f); the session ends.
REBOOT_COMMANDS = DROP_COMMANDS[:3] + [
    "echo '### restarting'; sync; sleep 1; reboot -f",
]

UNINSTALL_COMMANDS = [
    "echo '### START'",
    # the shell itself inherits LD_PRELOAD when the hook is active: without the library every
    # later program would fail to start (a missing LD_PRELOAD file is fatal), so drop it first
    "unset LD_PRELOAD; rm -f /setting/mode/dmode; rm -f /setting/env.txt /setting/nex5n.arm /setting/nex5n.so /setting/nex5p.so /setting/nex5k.so /setting/nex5s.so /setting/nex5n.roll; "
    "ls -la /setting /setting/mode; echo STEP-UNINSTALL-DONE",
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

    sent = threading.Event()

    def send():
        try:
            time.sleep(1)
            rest = commands
            if commands and commands[0] == "echo '### START'":
                # wait for the shell: right after a resume the console first replays the kernel's
                # log, and lines typed then were lost (2026-12-13). Typed as ST''ART so the echo of
                # the typed line doesn't count; resent every 5 s, for up to 60 s.
                rest = commands[1:]
                for _ in range(12):
                    ours.sendall(b"echo '### ST''ART'\n")
                    t0 = time.time()
                    while time.time() - t0 < 5 and b"### START" not in out:
                        time.sleep(0.2)
                    if b"### START" in out:
                        break
                time.sleep(0.5)
            for c in rest:
                if isinstance(c, tuple):            # ("wait", marker): until the camera prints it
                    t0, m = time.time(), c[1].encode("latin1")
                    while time.time() - t0 < 180 and m not in out:
                        time.sleep(0.2)
                    continue
                ours.sendall((c + "\n").encode("latin1"))
                time.sleep(0.5)
        except OSError:
            pass
        sent.set()

    def talk():
        threading.Thread(target=send, daemon=True).start()
        deadline = None
        ours.settimeout(1)
        while deadline is None or time.time() < deadline:
            if deadline is None and sent.is_set():
                deadline = time.time() + timeout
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
        if "--install" in sys.argv:
            cmds = install_commands()
        elif "--uninstall" in sys.argv:
            cmds = UNINSTALL_COMMANDS
        elif "--roll" in sys.argv:
            cmds = roll_commands()
        elif "--status" in sys.argv:
            cmds = STATUS_COMMANDS
        elif "--keys" in sys.argv or "--setlog" in sys.argv:
            cmds = KEYS_COMMANDS
        elif "--reboot" in sys.argv:
            run_terminal(backend, REBOOT_COMMANDS, path, timeout=60, end=b"### NO END")
            log(f"saved {os.path.basename(path)} (the camera restarted)")
            return
        elif "--drop" in sys.argv:
            run_terminal(backend, DROP_COMMANDS, path, timeout=900, end=b"### NO END")
            log(f"saved {os.path.basename(path)} (the session ended: battery pulled, or 15 min passed)")
            return
        else:
            cmds = MAPS_COMMANDS if "--maps" in sys.argv else CHECK_COMMANDS if "--check" in sys.argv else COMMANDS
        data = run_terminal(backend, cmds, path, timeout=600)
    log(f"saved {os.path.basename(path)}: {len(data):,} bytes" + ("" if data.count(b"### END") >= 2 else " (no END marker: cut short)"))


def wait_for_senser(seconds):
    deadline = time.time() + seconds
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
