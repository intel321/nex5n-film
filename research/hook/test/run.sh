#!/bin/sh
# Offline proof of the im.elf hook under qemu (research/hook/README.md). No camera involved.
#
#   sh research/hook/test/run.sh       Git Bash, repo root: runs itself inside nex5n-arm:1
#
# Builds the hook (../build.sh), a mock libObj.so and a test program, then runs:
#   1. the mock: other site untouched, frame site drawn, lock/unlock balanced, NEX5N_OFF,
#      default offset (no match), lock failures, wrong format/size, stride, a framebuffer
#      bitmap that re-enters the hook, 300 frames; frame dump -> frame_on.png; the frame
#      counter (1j-1m); the film shelf, driven by NEX5N_TEST_KEYS (1n-1r) -> shelf_*.png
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

# The film shelf. NEX5N_TEST_KEYS gives one key after each drawn frame, through shelf_key, as the
# key thread will. The table's order (films.h): ... 64 TRI-X 400, 65 XP2 SUPER, 66 CINESTILL 400T,
# 67 CINESTILL 800T (the last), 0 EKTAR 100 (the first) ... 6 PORTRA 160VC, 7 PORTRA 400.
px() {  # px <raw> <x> <y>: the pixel's value, 4 hex digits
  python3 -c "import sys,struct; d=open(sys.argv[1],'rb').read(); x,y=int(sys.argv[2]),int(sys.argv[3]); print('%04x' % struct.unpack_from('<H', d, 2*(y*640+x))[0])" /r$1 $2 $3
}
step "1n. the shelf: opens at the loaded film, moves (wrapping), 24, OK loads a roll; the next photo is 1"
roll "9 36 1020300 TRI-X 400"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- -E "NEX5N_TEST_KEYS=open down down down down left ok" \
  /tmp/t/t_count frames:1 frames:1 dump:/tmp/1n-open.raw frames:4 dump:/tmp/1n-moved.raw frames:1 dump:/tmp/1n-24.raw \
  frames:1 dump:/tmp/1n-loaded.raw frames:2 frames:1 dump:/tmp/1n-last.raw frames:1 dump:/tmp/1n-after.raw \
  $D/DSC00301.JPG $D/DSC00301.ARW $D/DSC00302.JPG > /tmp/1n.out 2>&1
expect 0 $? "forwarded"
grep -E 'shelf|test key|roll loaded|photo' /tmp/1n.out
echo "roll file: $(got) ($(wc -c < /r$J) bytes)"
grep -q '^\[nex5n\] shelf open sel=64 film=TRI-X 400$' /tmp/1n.out; expect 0 $? "opens at the loaded film (TRI-X 400, 64)"
[ "$(grep -c 'test key .* used' /tmp/1n.out)" = 7 ]; expect 0 $? "all 7 keys used"
grep -q '^\[nex5n\] roll loaded at=shelf frame=0/24 film=EKTAR 100 lastkey=1020300$' /tmp/1n.out
expect 0 $? "4 x DOWN from 64 wraps to EKTAR 100 (0); LEFT = 24; lastkey = the last photo's"
grep -q '^\[nex5n\] shelf closed$' /tmp/1n.out; expect 0 $? "OK closes the shelf"
grep -q 'photo key=1020301 frame=1/24' /tmp/1n.out && [ "$(grep -c '\[nex5n\] photo' /tmp/1n.out)" = 2 ]
expect 0 $? "the next photo counts as 1/24, its twin not at all"
[ "$(got)" = "2 24 1020302 EKTAR 100" ] && [ $(wc -c < /r$J) = 64 ]; expect 0 $? "roll file: 2 24 1020302 EKTAR 100, 64 bytes"
# pixels: (100,120) is in the shelf, (380,20) in the strip's widest box only. Each frames:N
# step starts from a bitmap filled with 0ab0, so a dump shows what that step's frames wrote.
echo "(100,120) (380,20): open $(px /tmp/1n-open.raw 100 120) $(px /tmp/1n-open.raw 380 20)," \
  "loaded $(px /tmp/1n-loaded.raw 100 120) $(px /tmp/1n-loaded.raw 380 20)," \
  "3 frames on $(px /tmp/1n-last.raw 100 120) $(px /tmp/1n-last.raw 380 20)," \
  "4 frames on $(px /tmp/1n-after.raw 100 120) $(px /tmp/1n-after.raw 380 20)"
[ "$(px /tmp/1n-open.raw 100 120)" != 0ab0 ] && [ "$(px /tmp/1n-open.raw 380 20)" = 0ab0 ]
expect 0 $? "open: the shelf drawn below the strip"
[ "$(px /tmp/1n-loaded.raw 100 120)" = 0000 ] && [ "$(px /tmp/1n-loaded.raw 380 20)" = 0000 ] &&
  [ "$(px /tmp/1n-last.raw 100 120)" = 0000 ] && [ "$(px /tmp/1n-last.raw 380 20)" = 0000 ]
expect 0 $? "loaded, and 3 frames on: the shelf's box and the strip's widest box cleared (transparent)"
[ "$(px /tmp/1n-after.raw 100 120)" = 0ab0 ] && [ "$(px /tmp/1n-after.raw 380 20)" = 0ab0 ]
expect 0 $? "4 frames on: the clearing has stopped"

step "1o. BACK changes nothing; keys reach the shelf only while it's open"
roll "5 36 1020400 PORTRA 400"
cp /r$J /tmp/roll-1o.before
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- -E "NEX5N_TEST_KEYS=up ok back open down down right roll back ok -" \
  /tmp/t/t_count frames:12 > /tmp/1o.out 2>&1
expect 0 $? "forwarded"
grep -E 'shelf|test key|roll loaded|photo' /tmp/1o.out
cmp -s /r$J /tmp/roll-1o.before && ! grep -q 'roll loaded' /tmp/1o.out; expect 0 $? "roll file unchanged, no roll loaded"
[ "$(grep 'test key' /tmp/1o.out | sed 's/.*test key //' | tr '\n' ',')" = "up passed on,ok passed on,back passed on,open used,down used,down used,right used,roll used,back used,ok passed on," ]
expect 0 $? "closed: only OPEN used; open: every key"
grep -q 'shelf open sel=7 film=PORTRA 400' /tmp/1o.out && grep -q 'shelf closed' /tmp/1o.out; expect 0 $? "opened at PORTRA 400 (7), closed"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- /tmp/t/t_count $D/DSC00401.JPG > /tmp/1o2.out 2>&1
[ "$(got)" = "6 36 1020401 PORTRA 400" ]; expect 0 $? "the roll counts on: 6/36"

step "1p. OK, then a photo before any frame: the photo thread loads the roll first, and counts 1"
roll "20 36 1020500 PORTRA 400"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- -E "NEX5N_TEST_KEYS=open up roll ok" \
  /tmp/t/t_count frames:4 $D/DSC00501.JPG frames:1 $D/DSC00502.JPG > /tmp/1p.out 2>&1
expect 0 $? "forwarded"
grep -E 'shelf|roll loaded|photo' /tmp/1p.out
[ "$(grep -E 'roll loaded|photo key' /tmp/1p.out | tr '\n' '|')" = "[nex5n] roll loaded at=shelf frame=0/24 film=PORTRA 160VC lastkey=1020500|[nex5n] photo key=1020501 frame=1/24|[nex5n] photo key=1020502 frame=2/24|" ]
expect 0 $? "UP from PORTRA 400 is PORTRA 160VC, ROLL 36 -> 24; loaded before the photo, which is 1/24"
[ "$(got)" = "2 24 1020502 PORTRA 160VC" ]; expect 0 $? "roll file: 2 24 1020502 PORTRA 160VC"

step "1q. UP from the first film wraps to the last; a film not in the table opens at the first"
roll "0 24 -1 EKTAR 100"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- -E "NEX5N_TEST_KEYS=open up ok" \
  /tmp/t/t_count frames:4 > /tmp/1q.out 2>&1
grep -E 'shelf open|roll loaded' /tmp/1q.out
[ "$(got)" = "0 24 -1 CINESTILL 800T" ]; expect 0 $? "EKTAR 100 (0), UP: CINESTILL 800T (67); 24 kept; lastkey -1 kept"
roll "3 12 1020600 MY OWN FILM"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- -E "NEX5N_TEST_KEYS=open ok" \
  /tmp/t/t_count frames:3 > /tmp/1q2.out 2>&1
grep -E 'shelf open|roll loaded' /tmp/1q2.out
grep -q 'shelf open sel=0 film=EKTAR 100' /tmp/1q2.out && [ "$(got)" = "0 36 1020600 EKTAR 100" ]
expect 0 $? "MY OWN FILM (12 frames): opens at EKTAR 100, a roll of 36"

step "1r. a roll loaded from the shelf is read back at the next start; off or disarmed, no shelf"
roll "2 24 1020302 EKTAR 100"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- -E "NEX5N_TEST_KEYS=open down ok" \
  /tmp/t/t_count frames:4 > /tmp/1r.out 2>&1
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- /tmp/t/t_count $D/DSC00303.JPG > /tmp/1r2.out 2>&1
grep -E 'load pid|photo' /tmp/1r2.out | sed 's/ libObj=.*film=/ ... film=/'
grep -q 'film=ELITE COLOR 200 frame=0/24 counter' /tmp/1r2.out && grep -q 'photo key=1020303 frame=1/24' /tmp/1r2.out
expect 0 $? "read back: ELITE COLOR 200 0/24, then 1/24"
roll "4 36 -1 PORTRA 400"
rm -f /r/tmp/arm-1r
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_ARM=/tmp/arm-1r -E NEX5N_LOG=- -E "NEX5N_TEST_KEYS=open ok" \
  /tmp/t/t_count frames:3 > /tmp/1r3.out 2>&1
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_OFF=1 -E NEX5N_LOG=- -E "NEX5N_TEST_KEYS=open ok" \
  /tmp/t/t_count frames:3 >> /tmp/1r3.out 2>&1
[ "$(got)" = "4 36 -1 PORTRA 400" ] && ! grep -qE 'shelf|test key|roll loaded' /tmp/1r3.out; expect 0 $? "disarmed / NEX5N_OFF: no frames drawn, no keys, roll unchanged"
step "1s. two threads: 300 photos (JPG + ARW) one a frame, while the frame thread loads 100 rolls"
# The frame thread takes "open down ok" over and over, so a load is often applied while the photo
# thread is counting. Whatever the timing: every photo counted once, each count one past the last
# (1 after a load), each load's lastkey the photo before it, and the file ends as the log does.
roll "0 36 -1 PORTRA 400"
KEYS=$(i=0; while [ $i -lt 100 ]; do printf 'open down ok '; i=$((i+1)); done)
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- -E "NEX5N_TEST_KEYS=$KEYS" \
  /tmp/t/t_count stress:300:1 > /tmp/1s.out 2>&1
expect 0 $? "600 callbacks forwarded, 300 frames drawn meanwhile"
grep -E 't_count|exit' /tmp/1s.out
python3 - /tmp/1s.out "$(got)" <<'PY'
import re, sys
frame, roll, film, last, loads, photos, bad = 0, 36, "PORTRA 400", -1, 0, 0, []
for l in open(sys.argv[1]).read().splitlines():
    m = re.match(r"\[nex5n\] roll loaded at=shelf frame=0/(\d+) film=(.+) lastkey=(-?\d+)$", l)
    if m:
        if int(m[3]) != last:
            bad.append(f"{l}: lastkey isn't the last photo's ({last})")
        frame, roll, film, loads = 0, int(m[1]), m[2], loads + 1
        continue
    m = re.match(r"\[nex5n\] photo key=(\d+) frame=(\d+)/(\d+)$", l)
    if m:
        k, f, r = map(int, m.groups())
        if k != (last + 1 if last >= 0 else 1050001) or f != min(frame + 1, roll) or r != roll:
            bad.append(f"{l}: after key {last}, frame {frame}/{roll}")
        frame, last, photos = f, k, photos + 1
    if "LOST" in l:
        bad.append(l)
end = f"{frame} {roll} {last} {film}"
print(f"{photos} photos, {loads} loads; log ends at '{end}', the file reads '{sys.argv[2]}'")
for b in bad[:10]:
    print("  BAD:", b)
sys.exit(1 if bad or photos != 300 or loads < 50 or end != sys.argv[2] else 0)
PY
expect 0 $? "every photo once, in order; loads at the right place; the file agrees"
python3 $T/to_png.py /r/tmp/1n-open.raw /out/shelf_open.png
python3 $T/to_png.py /r/tmp/1n-24.raw /out/shelf_24.png
python3 $T/to_png.py /r/tmp/1n-loaded.raw /out/shelf_loaded.png
echo "wrote shelf_open.png (TRI-X 400, through the hook), shelf_24.png, shelf_loaded.png (the clearing frame)"

step "1t. keys: the soft key opens the shelf and never reaches Sony; other keys untouched"
roll "3 36 1020300 PORTRA 400"
KF() { grep 'keys forwarded' "$1" | sed 's/.*keys forwarded: //'; }
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- /tmp/t/t_count \
  key:15010092 key:15010091 key:150100d2 key:11012006 key:150100d1 key:15010012 key:15010011 > /tmp/1t.out 2>&1
expect 0 $? "forwarded, nothing freed twice"
grep -E 'nex5n\] key' /tmp/1t.out
echo "forwarded: $(KF /tmp/1t.out)"
[ "$(KF /tmp/1t.out)" = "15010092 15010091 11012006 15010012 15010011 | dropped 2" ]
expect 0 $? "soft key press + release dropped (shelf open); the half-press closes it and goes on"
grep -q 'counter keys' /tmp/1t.out; expect 0 $? "load line says keys"

step "1u. keys: the shelf's keys are kept from Sony; OK loads the roll"
roll "3 36 1020300 PORTRA 400"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_SET=0 -E NEX5N_LOG=- /tmp/t/t_count \
  key:150100d2 key:150100d1 key:150100a2 key:150100a1 key:150100a2 key:150100a4 key:150100a1 \
  key:15070070 key:15010092 key:15010091 key:150100c2 key:150100c1 key:15010082 key:15010081 \
  key:15010092 key:15010091 $D/DSC00301.JPG > /tmp/1u.out 2>&1
expect 0 $? "forwarded, freed once each"
grep -E 'nex5n\] (key|roll loaded|photo)' /tmp/1u.out
echo "forwarded: $(KF /tmp/1u.out); roll file: $(got)"
[ "$(KF /tmp/1u.out)" = "15010092 15010091 | dropped 14" ]; expect 0 $? "14 shelf events dropped; UP after closing goes on"
python3 - /hook/films.h "$(got)" <<'PY'
import re, sys
src = open(sys.argv[1]).read()
blob = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', src.split("nex5n_film_names[] =")[1].split(";")[0]))
pool = blob.replace("\\0", "\0")
offs = [int(x) for x in re.findall(r'\{\s*(\d+),', src.split("nex5n_films[NEX5N_FILMS] =")[1])]
names = [pool[o:pool.index("\0", o)] for o in offs]
got = sys.argv[2]
print("films in table:", len(names))
i = names.index("PORTRA 400") if "PORTRA 400" in names else -1
# down, down, down's repeat, wheel right, up: +4 -1 = +3
want = names[(i + 3) % len(names)] if i >= 0 else "?"
print("expected film:", want, "| file:", got)
sys.exit(0 if got == f"1 24 1020301 {want}" else 1)
PY
expect 0 $? "film 3 down from PORTRA 400, roll of 24, the next photo is 1"

step "1v. keys: the shutter closes the shelf and still reaches Sony"
roll "3 36 1020300 PORTRA 400"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- /tmp/t/t_count \
  key:150100d2 key:150100d1 key:150100a2 key:15010012 key:15010011 key:150100a1 key:15010032 > /tmp/1v.out 2>&1
expect 0 $? "forwarded"
echo "forwarded: $(KF /tmp/1v.out); roll file: $(got)"
[ "$(KF /tmp/1v.out)" = "15010012 15010011 150100a1 15010032 | dropped 3" ] && [ "$(got)" = "3 36 1020300 PORTRA 400" ]
expect 0 $? "S1 forwarded, roll unchanged (DOWN's release after closing goes on: harmless)"

step "1w. keys: the soft key again closes the shelf; off, disarmed or NEX5N_KEYS=0 pass all"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- /tmp/t/t_count \
  key:150100d2 key:150100d1 key:150100a2 key:150100a1 key:150100d2 key:150100d1 key:15010092 key:15010091 > /tmp/1w.out 2>&1
[ "$(KF /tmp/1w.out)" = "15010092 15010091 | dropped 6" ] && [ "$(got)" = "3 36 1020300 PORTRA 400" ]
expect 0 $? "open, DOWN, close: 6 dropped, roll unchanged; UP afterwards goes on"
SEQ="key:150100d2 key:150100d1 key:150100a2 key:150100a1"
for opt in "-E NEX5N_OFF=1" "-E NEX5N_ARM=/tmp/arm-none" "-E NEX5N_KEYS=0"; do
  $Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J $opt -E NEX5N_LOG=- /tmp/t/t_count $SEQ > /tmp/1w2.out 2>&1
  [ "$(KF /tmp/1w2.out)" = "150100d2 150100d1 150100a2 150100a1 | dropped 0" ]; expect 0 $? "$opt: all forwarded as they came"
done
$Q $M -E NEX5N_ROLL=$J /tmp/t/t_count $SEQ > /tmp/1w3.out 2>&1
[ "$(KF /tmp/1w3.out)" = "150100d2 150100d1 150100a2 150100a1 | dropped 0" ]; expect 0 $? "no hook: same"

step "1x. keys: loading a film sends ISO, WB and Creative Style as Sony's menus do"
roll "3 36 1020300 PORTRA 400"
# the shelf from PORTRA 400 down to TRI-X 400, in films.h order
TX=$(grep -o '/\* [A-Z0-9 .-]*ISO [0-9]*' /hook/films.h | grep -n 'TRI-X 400 ' | cut -d: -f1)
P4=$(grep -o '/\* [A-Z0-9 .-]*ISO [0-9]*' /hook/films.h | grep -n 'PORTRA 400 ' | cut -d: -f1)
STEPS=""; i=$P4; while [ $i -lt $TX ]; do STEPS="$STEPS key:150100a2 key:150100a1"; i=$((i+1)); done
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_LOG=- /tmp/t/t_count \
  key:150100d2 key:150100d1 $STEPS key:15010082 key:15010081 frames:2 > /tmp/1x.out 2>&1
expect 0 $? "forwarded"
grep -E 'nex5n\] (set|key ok)|requests' /tmp/1x.out
echo "roll file: $(got)"
grep -q 'requests: cmd=0x3f 1ed=17 ; cmd=0x12 136=14 139=0 13c=0 13f=55 ; cmd=0x26 17f=6 182=3 185=0 188=-1 ; $' /tmp/1x.out
expect 0 $? "TRI-X 400: ISO 400 (0x11), C.Temp 5500 K, B/W contrast +3 sharpness -1"
grep -q 'keys forwarded: 11004003 11004003 11004003 | ' /tmp/1x.out; expect 0 $? "3 requests pushed, byte 9 set"
case "$(got)" in "0 36 "*"TRI-X 400") true;; *) false;; esac; expect 0 $? "roll loaded"
grep -q 'counter keys set' /tmp/1x.out; expect 0 $? "load line says set"
$Q $M $P -E NEX5N_FRAME_RA=$RA -E NEX5N_ROLL=$J -E NEX5N_SET=0 -E NEX5N_LOG=- /tmp/t/t_count \
  key:150100d2 key:150100d1 key:15010082 key:15010081 > /tmp/1x2.out 2>&1
! grep -q 'requests:' /tmp/1x2.out && grep -q 'keys forwarded: | ' /tmp/1x2.out; expect 0 $? "NEX5N_SET=0: no requests"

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
