#!/bin/sh
# Offline proof of the im.elf hook under qemu (research/hook/README.md). No camera involved.
#
#   sh research/hook/test/run.sh       Git Bash, repo root: runs itself inside nex5n-arm:1
#
# Builds the hook (../build.sh), a mock libObj.so and a test program, then runs:
#   1. the mock: other site untouched, frame site drawn, lock/unlock balanced, NEX5N_OFF,
#      default offset (no match), lock failures, wrong format/size, stride, a framebuffer
#      bitmap that re-enters the hook, 300 frames; frame dump -> frame_on.png
#   2. the real im.elf with the hook preloaded: the constructor's log line, compared with
#      LD_TRACE_LOADED_OBJECTS (im.elf stops at /dev/uipc, as expected)
#   3. ELF checks of the built library
# Outputs in research/tools/build/hook (git-ignored).
set -e
if ! command -v arm-linux-gnueabi-gcc >/dev/null 2>&1; then
  export MSYS_NO_PATHCONV=1
  REPO=$(cd "$(dirname "$0")/../../.." && (pwd -W 2>/dev/null || pwd))
  mkdir -p "$(dirname "$0")/../../tools/build/hook"
  exec docker run --rm \
    -v "$REPO/research/hook:/hook:ro" \
    -v "$REPO/research/toolchain:/tc:ro" \
    -v "$REPO/research/tools/sysroot:/sysroot:ro" \
    -v "$REPO/research/tools/build/hook:/out" \
    nex5n-arm:1 sh /hook/test/run.sh "$@"
fi

T=/hook/test
CC=arm-linux-gnueabi-gcc
OBJDUMP=arm-linux-gnueabi-objdump
Q="sh /tc/qrun.sh"
SYSROOT=/sysroot
COMMON="-march=armv6k -mtune=mpcore -mfloat-abi=soft -Os -Wall -fno-stack-protector \
  -U_FORTIFY_SOURCE -fno-unwind-tables -fno-asynchronous-unwind-tables -I/tc/tests"
LDCOMMON="-nostdlib -Wl,--hash-style=both -Wl,-z,noseparate-code \
  -L$SYSROOT/lib -L$SYSROOT/usr/lib -Wl,-rpath-link=$SYSROOT/lib:$SYSROOT/usr/lib"
step() { printf '\n=== %s\n' "$*"; }
fails=0
expect() {  # expect <wanted rc> <got rc> <what>
  if [ "$1" = "$2" ]; then echo "--> $3: ok"; else echo "--> $3: FAIL (rc $2)"; fails=$((fails+1)); fi
}

step "build"
sh /hook/build.sh
mkdir -p /out/mock
# mock libObj: Thumb like the real one, PIC, default visibility, no identical-code folding.
# --use-blx: export the Thumb functions themselves (value | 1, as in libObj), not ARM glue stubs
$CC -mthumb $COMMON -fno-ipa-icf -fPIC -shared -Wl,-z,defs -Wl,--use-blx $LDCOMMON -Wl,-soname,libObj.so \
  -o /out/mock/libObj.so $T/mock_libobj.c -lsonyc -lgcc
$CC -marm $COMMON -fno-pie -no-pie -nostartfiles -Wl,--dynamic-linker=/lib/libsonyld.so $LDCOMMON \
  -o /out/t_grm /tc/tests/crt0.c $T/t_grm.c /out/mock/libObj.so -lsonyc -lgcc
$CC -marm $COMMON -fno-pie -no-pie -nostartfiles -Wl,--dynamic-linker=/lib/libsonyld.so $LDCOMMON \
  -o /out/t_count /tc/tests/crt0.c $T/t_count.c /out/mock/libObj.so -lsonyc -lgcc

step "mock call sites: both reach GRM_bitmapGetPhysicalAddress through the PLT"
$OBJDUMP -d /out/mock/libObj.so > /tmp/mock.dis
for f in mock_frame_site mock_other_site; do
  echo "$f:"
  awk "/<$f>:/,/^\$/" /tmp/mock.dis
done
echo "its PLT entry (Thumb 'bx pc' stub, then ARM code loading the GOT slot):"
awk '/<GRM_bitmapGetPhysicalAddress@plt>:/,/^$/' /tmp/mock.dis
echo "dynamic symbols (Thumb: odd values):"
arm-linux-gnueabi-readelf -sW --dyn-syms /out/mock/libObj.so | grep -E ' (GRM_bitmap|mock_(frame|other)_site)'
CALL=$(awk '/<mock_frame_site>:/,/^$/' /tmp/mock.dis | grep 'GRM_bitmapGetPhysicalAddress@plt' | head -1 \
  | awk '{sub(":","",$1); print $1}')
[ -n "$CALL" ] || { echo "frame site call not found"; exit 1; }
RA=$(printf '%x' $((0x$CALL + 4 + 1)))      # 4-byte Thumb bl/blx, | 1 for Thumb
echo "frame call at mock libObj+0x$CALL -> return address libObj+0x$RA (NEX5N_FRAME_RA=$RA)"

M="-E LD_LIBRARY_PATH=/tmp/t/mock"
P="-E LD_PRELOAD=/tmp/t/libnex5nhook.so"

step "1a. mock, no hook: nothing changes"
set +e
$Q $M /tmp/t/t_grm off; expect 0 $? "no hook"

step "1b. mock, hook ON (NEX5N_FRAME_RA=$RA, log to stderr)"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_LOG=- /tmp/t/t_grm on /tmp/frame_on.raw 2>&1
expect 0 $? "hook on"

step "1c. mock, NEX5N_OFF=1 (kill switch): forwards only"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_OFF=1 -E NEX5N_LOG=- /tmp/t/t_grm off 2>&1
expect 0 $? "NEX5N_OFF"

step "1d. mock, default offset 0x59edef (no override): no call site matches, nothing drawn"
$Q $M $P -E NEX5N_LOG=/tmp/nex5n-1d.log /tmp/t/t_grm off; expect 0 $? "default offset"
cat /r/tmp/nex5n-1d.log

step "1e. mock, NEX5N_FILM override reaches the overlay"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E "NEX5N_FILM=tri-x 400" -E NEX5N_LOG=/tmp/nex5n-1e.log \
  /tmp/t/t_grm on /tmp/frame_film.raw > /tmp/1e.out; expect 0 $? "film override"
grep -E '^\[nex5n\] load|^  frame site:' /r/tmp/nex5n-1e.log /tmp/1e.out

step "1f. mock, NEX5N_ARM names a missing file: disarmed, forwards only"
rm -f /r/tmp/nex5n.arm
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ARM=/tmp/nex5n.arm -E NEX5N_LOG=- /tmp/t/t_grm off 2>&1 | grep -E 'load|checks'
expect 0 $? "disarmed without the arm file"
[ ! -e /r/tmp/nex5n.arm ]; expect 0 $? "a disarmed run never writes the arm file"

step "1g. mock, the arm file exists: drawn; deleted at load, written back after 300 drawn frames"
touch /r/tmp/nex5n.arm
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ARM=/tmp/nex5n.arm -E NEX5N_LOG=- /tmp/t/t_grm on /tmp/frame_arm.raw > /tmp/1g.out 2>&1
expect 0 $? "armed run: t_grm checks"
grep -E 'load|re-armed|checks' /tmp/1g.out
grep -q 'load pid=.* on armed ' /tmp/1g.out && grep -q 're-armed after frames=300' /tmp/1g.out && [ -e /r/tmp/nex5n.arm ]
expect 0 $? "consumed at load, re-armed after 300 frames"
rm -f /r/tmp/nex5n.arm

step "1i. mock, lock busy (-8, as on the camera): the overlay goes into the plane through 'memory'"
# a sparse file stands in for /dev/mem; the mock reports the real plane address 0x859bf000
rm -f /r/tmp/mem; truncate -s $((0x86000000)) /r/tmp/mem
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_MEM=/tmp/mem -E NEX5N_LOG=- /tmp/t/t_grm on /tmp/frame_busy.raw 2>&1 \
  | grep -E 'frame #|exit|checks'
expect 0 $? "busy lock: t_grm checks (mock buffer untouched, no unlock)"
python3 - /r/tmp/mem /r/tmp/frame_on.raw <<'PY'
import sys
m = open(sys.argv[1], 'rb'); m.seek(0x859bf000); plane = m.read(640 * 480 * 2)
ref = open(sys.argv[2], 'rb').read()
m.seek(0x85929000); other = m.read(640 * 480 * 2)
px = [plane[i:i + 2] for i in range(0, len(plane), 2)]
written = [i for i, p in enumerate(px) if p != b'\0\0']
bad = [i for i in written if ref[2 * i:2 * i + 2] != px[i]]
print(f"plane 0x859bf000: {len(written)} pixels written, {len(bad)} differ from a locked draw; "
      f"other plane untouched: {other.count(0) == len(other)}; bytes outside the planes: checked below")
sys.exit(0 if written and not bad and other.count(0) == len(other) else 1)
PY
expect 0 $? "busy lock: overlay written at the plane's offset, same pixels as a locked draw"
python3 - /r/tmp/mem <<'PY'
import os, sys
# nothing written outside 0x859bf000 + 0x96000: on a sparse file, any write elsewhere allocates blocks
f = open(sys.argv[1], 'rb'); size = os.fstat(f.fileno()).st_size
off, used = 0, 0
SEEK_DATA, SEEK_HOLE = 3, 4
while True:
    try: off = os.lseek(f.fileno(), off, SEEK_DATA)
    except OSError: break
    end = os.lseek(f.fileno(), off, SEEK_HOLE)
    print(f"  data at {off:#x}-{end:#x}")
    if off < 0x859bf000 - 0x1000 or end > 0x859bf000 + 0x96000 + 0x1000: used += 1
    off = end
sys.exit(used)
PY
expect 0 $? "busy lock: nothing written outside the plane"
rm -f /r/tmp/mem

step "1j. the frame counter: one frame per photo number, the roll file written after each"
J=/tmp/roll-1j
roll() { printf '%-63s\n' "$1" > /r$J; }      # what the installer writes: 64 bytes
got() { tr -s ' ' < /r$J | sed 's/ $//'; }     # the file without its padding
roll "0 36 -1 PORTRA 400"
D=ms:/DCIM/102MSDCF
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- /tmp/t/t_count \
  $D/DSC00287.JPG $D/DSC00287.ARW $D/DSC00288.JPG "!$D/DSC00289.JPG" - u:$D/DSC00289.JPG \
  ms:/DCIM/103MSDCF/DSC00001.JPG nopath.JPG > /tmp/1j.out 2>&1
expect 0 $? "every callback forwarded unchanged"
grep -E 'photo|t_count|load' /tmp/1j.out
echo "roll file: $(got) ($(wc -c < /r$J) bytes)"
[ "$(got)" = "4 36 1030001 PORTRA 400" ] && [ $(wc -c < /r$J) = 64 ]; expect 0 $? "4 frames (ARW twin, error, no path, no number skipped)"
[ "$(grep -c '\[nex5n\] photo' /tmp/1j.out)" = 4 ]; expect 0 $? "4 photo log lines"

step "1k. a loaded roll: read at load; the counter stops at the roll's end"
roll "34 36 1020100 tri-x 400"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- /tmp/t/t_count \
  $D/DSC00100.JPG $D/DSC00101.JPG $D/DSC00102.JPG $D/DSC00103.JPG > /tmp/1k.out 2>&1
expect 0 $? "forwarded"
grep -E 'photo|load' /tmp/1k.out | cut -c1-150
grep -q 'film=TRI-X 400 frame=34/36 counter' /tmp/1k.out; expect 0 $? "load line shows the roll"
echo "roll file: $(got) ($(wc -c < /r$J) bytes)"
[ "$(got)" = "36 36 1020103 TRI-X 400" ]; expect 0 $? "same key as the roll's last skipped; stops at 36"

step "1l. a roll loaded from outside: taken at the next photo, or within 64 drawn frames"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- /tmp/t/t_count \
  $D/DSC00200.JPG "write:0 24 -1 hp5 plus 400" $D/DSC00201.JPG "write:5 24 -1 ektar 100" frames:63 \
  frames:1 $D/DSC00202.JPG frames:200 > /tmp/1l.out 2>&1
expect 0 $? "forwarded"
grep -E 'photo|roll loaded' /tmp/1l.out
echo "roll file: $(got) ($(wc -c < /r$J) bytes)"
[ "$(got)" = "6 24 1020202 EKTAR 100" ] && [ $(wc -c < /r$J) = 64 ]; expect 0 $? "both rolls taken, counted on"
[ "$(grep 'roll loaded' /tmp/1l.out | tr '\n' '|')" = "[nex5n] roll loaded at=photo frame=0/24 film=HP5 PLUS 400|[nex5n] roll loaded at=frames frame=5/24 film=EKTAR 100|" ]
expect 0 $? "HP5 at the next photo; EKTAR at drawn frame 64, once"
roll "9 36 -1 PORTRA 400"
rm -f /r/tmp/arm-1l
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_ARM=/tmp/arm-1l -E NEX5N_LOG=- /tmp/t/t_count \
  $D/DSC00300.JPG > /tmp/1l2.out 2>&1
expect 0 $? "disarmed: forwarded"
[ "$(got)" = "9 36 -1 PORTRA 400" ] && ! grep -q 'nex5n. photo' /tmp/1l2.out; expect 0 $? "disarmed: not counted"
$Q $M -E NEX5N_ROLL=$J /tmp/t/t_count $D/DSC00300.JPG > /dev/null 2>&1; expect 0 $? "no hook: same results"
rm -f /r$J
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- /tmp/t/t_count $D/DSC00400.JPG > /tmp/1l3.out 2>&1
[ $? = 0 ] && [ ! -e /r$J ] && grep -q 'photo key=1020400 frame=1/36' /tmp/1l3.out; expect 0 $? "no roll file: counts in RAM, creates nothing"

step "1m. the log: the last boot's moves to .1 at load; at most 2000 lines a process"
rm -f /r/tmp/nex5n-1m.log /r/tmp/nex5n-1m.log.1
echo "last boot" > /r/tmp/nex5n-1m.log
roll "0 36 -1 PORTRA 400"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=/tmp/nex5n-1m.log /tmp/t/t_count many:2100:1 > /tmp/1m.out 2>&1
expect 0 $? "2100 photos forwarded"
echo ".1: $(cat /r/tmp/nex5n-1m.log.1); log: $(wc -l < /r/tmp/nex5n-1m.log) lines, $(wc -c < /r/tmp/nex5n-1m.log) bytes; roll: $(got)"
[ "$(cat /r/tmp/nex5n-1m.log.1)" = "last boot" ]; expect 0 $? "the old log moved to .1"
[ "$(wc -l < /r/tmp/nex5n-1m.log)" = 2000 ] && head -1 /r/tmp/nex5n-1m.log | grep -q 'load pid'; expect 0 $? "2000 lines, load line first"
[ "$(got)" = "36 36 1042100 PORTRA 400" ]; expect 0 $? "counting goes on past the log's end"

step "1h. a program without libObj (busybox): loads, stays silent with a log file"
rm -f /r/tmp/nex5n-bb.log
$Q $P -E NEX5N_LOG=/tmp/nex5n-bb.log /bin/busybox true; expect 0 $? "busybox runs with the hook"
[ ! -e /r/tmp/nex5n-bb.log ]; expect 0 $? "no log written outside im.elf"
$Q $P -E NEX5N_LOG=- /bin/busybox true 2>&1 | grep -q 'load pid=.* libObj=0x0 '; expect 0 $? "stderr log still works (shell test)"
set -e
python3 $T/to_png.py /r/tmp/frame_on.raw /out/frame_on.png
python3 $T/to_png.py /r/tmp/frame_film.raw /out/frame_film.png
cp /r/tmp/frame_on.raw /out/
echo "wrote frame_on.png, frame_film.png"

step "2. real im.elf: libraries resolve with the hook preloaded (LD_TRACE_LOADED_OBJECTS)"
$Q $P -E LD_TRACE_LOADED_OBJECTS=1 /usr/bin/im.elf 2>&1 | grep -E 'libnex5nhook|libObj|libsonydl|not found' || true
echo "(the trace prints no addresses; where libObj.so is mapped, from qemu -strace:)"
set +e
timeout 60 $Q -strace $P /usr/bin/im.elf 2>&1 | grep -A5 'open("/usr/lib/libObj.so"' | grep -E 'open|mmap2' | head -4
set -e
step "2b. real im.elf with the hook preloaded, NEX5N_LOG=/tmp/nex5n.log"
set +e
timeout 60 $Q $P -E NEX5N_LOG=/tmp/nex5n.log /usr/bin/im.elf 2>&1 | head -5
set -e
echo "--- /tmp/nex5n.log:"
cat /r/tmp/nex5n.log || echo "NO LOG"
echo "--- libObj.so's own GRM_bitmapGetPhysicalAddress (file address):"
arm-linux-gnueabi-nm -D $SYSROOT/usr/lib/libObj.so | grep -E ' GRM_bitmap(GetPhysicalAddress|WriteLockBits|WriteUnlockBits|GetRowPixelCount)$'
step "2c. real im.elf, NEX5N_OFF=1"
set +e
rm -f /r/tmp/nex5n.log
timeout 60 $Q $P -E NEX5N_OFF=1 -E NEX5N_LOG=/tmp/nex5n.log /usr/bin/im.elf > /dev/null 2>&1
cat /r/tmp/nex5n.log
set -e

step "3. ELF checks: /out/libnex5nhook.so"
L=/out/libnex5nhook.so
ls -l $L /out/libnex5nhook.stripped.so | awk '{print $5, $9}'
arm-linux-gnueabi-size $L
arm-linux-gnueabi-readelf -h $L | grep -E 'Type|Flags'
arm-linux-gnueabi-readelf -lW $L | grep -E 'LOAD|GNU_STACK|INTERP'
echo "PT_LOAD count: $(arm-linux-gnueabi-readelf -lW $L | grep -c ' LOAD ')"
arm-linux-gnueabi-readelf -dW $L | grep -E 'NEEDED|SONAME|INIT|FINI|TEXTREL|SYMBOLIC|BIND_NOW|FLAGS'
arm-linux-gnueabi-readelf -VW $L | grep -E 'Version (needs|definition)' || echo "(no symbol versioning)"
arm-linux-gnueabi-readelf -A $L | grep -E 'CPU_arch|ISA_use|FP_arch|ABI_VFP_args|ABI_PCS'
echo "exported: $(arm-linux-gnueabi-nm -D --defined-only $L | awk '{print $3}' | tr '\n' ' ')"
echo "undefined: $(arm-linux-gnueabi-nm -D --undefined-only $L | awk '{print $2}' | tr '\n' ' ')"
for s in $(arm-linux-gnueabi-nm -D --undefined-only $L | awk '{print $2}'); do
  where=""
  for lib in $SYSROOT/lib/libsonyc.so $SYSROOT/lib/libsonydl.so; do
    arm-linux-gnueabi-nm -D --defined-only $lib 2>/dev/null | awk '{print $3}' | grep -qx "$s" && where="$where $(basename $lib)"
  done
  echo "  $s ->${where:- NOT FOUND}"
done
echo "instructions newer than ARMv6K (movw/movt/Thumb-2/VFP/NEON/dmb): $($OBJDUMP -d $L | awk -F'\t' '{print $3}' \
  | grep -cE '^(movw|movt|ubfx|sbfx|bfi|bfc|rbit|cbz|cbnz|dmb|dsb|isb|v[a-z]+)')"
echo "atomics: $($OBJDUMP -d $L | awk -F'\t' '{print $3}' | grep -cE '^(ldrex|strex)') ldrex/strex, barrier = ARMv6 'mcr p15 c7 c10 5'"

step "summary"
echo "failed scenario groups: $fails"
exit $fails
