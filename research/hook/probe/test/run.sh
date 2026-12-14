#!/bin/sh
# Offline proof of the once-per-shot probe under qemu (research/hook/probe/README.md). No camera.
#
#   sh research/hook/probe/test/run.sh     Git Bash, repo root: runs itself inside nex5n-arm:1
#
# Builds the probe (../build.sh), a mock libmpr.so, a mock libObj.so and a test program, then:
#   1. the mocks: 3 "photos" with and without the probe (forwarding must be invisible), the log's
#      counts, call sites, file numbers; log thinning; NEX5N_PROBE_OFF; a program without libmpr
#   2. the real im.elf with the probe preloaded (alone, then next to the hook): every candidate's
#      real address in libmpr.so, against nm (im.elf stops at /dev/uipc, as expected)
#   3. ELF checks of the built library
# Outputs in research/tools/build/probe (git-ignored).
set -e
if ! command -v arm-linux-gnueabi-gcc >/dev/null 2>&1; then
  export MSYS_NO_PATHCONV=1
  REPO=$(cd "$(dirname "$0")/../../../.." && (pwd -W 2>/dev/null || pwd))
  mkdir -p "$(dirname "$0")/../../../tools/build/probe" "$(dirname "$0")/../../../tools/build/hook"
  exec docker run --rm \
    -v "$REPO/research/hook/probe:/probe:ro" \
    -v "$REPO/research/toolchain:/tc:ro" \
    -v "$REPO/research/tools/sysroot:/sysroot:ro" \
    -v "$REPO/research/tools/build/hook:/hookbuild:ro" \
    -v "$REPO/research/tools/build/probe:/out" \
    nex5n-arm:1 sh /probe/test/run.sh "$@"
fi

T=/probe/test
CC=arm-linux-gnueabi-gcc
OBJDUMP=arm-linux-gnueabi-objdump
NM=arm-linux-gnueabi-nm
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
has() {     # has <file> <extended regex> <what>
  if grep -qE "$2" "$1"; then echo "--> $3: ok"; else echo "--> $3: FAIL (no /$2/)"; fails=$((fails+1)); fi
}
hasnt() {
  if grep -qE "$2" "$1"; then echo "--> $3: FAIL (/$2/ present)"; fails=$((fails+1)); else echo "--> $3: ok"; fi
}

step "build"
sh /probe/build.sh
rm -rf /out/mock && mkdir -p /out/mock
# mocks: Thumb like the real libraries, PIC, default visibility, exports with odd (Thumb) values
$CC -mthumb $COMMON -fno-ipa-icf -fPIC -shared -Wl,-z,defs -Wl,--use-blx $LDCOMMON -Wl,-soname,libmpr.so \
  -o /out/mock/libmpr.so $T/mock_mpr.c -lsonyc -lgcc
$CC -mthumb $COMMON -fno-ipa-icf -fPIC -shared -Wl,-z,defs -Wl,--use-blx $LDCOMMON -Wl,-soname,libObj.so \
  -o /out/mock/libObj.so $T/mock_obj.c /out/mock/libmpr.so -lsonyc -lgcc
$CC -marm $COMMON -fno-pie -no-pie -nostartfiles -Wl,--dynamic-linker=/lib/libsonyld.so $LDCOMMON \
  -o /out/t_probe /tc/tests/crt0.c $T/t_probe.c /out/mock/libObj.so /out/mock/libmpr.so -lsonyc -lgcc

step "mock call sites go through the PLT (as libObj -> libmpr and libmpr -> itself do)"
$OBJDUMP -d /out/mock/libObj.so > /tmp/obj.dis
$OBJDUMP -d /out/mock/libmpr.so > /tmp/mpr.dis
site() {    # site <dis> <function> <plt symbol part>: return address (Thumb bl/blx + 4, | 1), hex
  a=$(awk "/<$2>:/,/^\$/" "$1" | grep "$3" | head -1 | awk '{sub(":","",$1); print $1}')
  [ -n "$a" ] && printf '%x' $((0x$a + 5))
}
RA_W=$(site /tmp/obj.dis mock_shot 'MprIf10WriteStill.*@plt')
RA_X=$(site /tmp/obj.dis mock_shot 'SetExifInfo.*@plt')
RA_D=$(site /tmp/mpr.dis mock_mpr_complete 'ConPutWriteStill.*@plt')
RA_L=$(site /tmp/mpr.dis '_ZN5MprIf10WriteStillEPNS_15WriteStillParamEPN3MPR9StillInfoEm' 'MprIfLog10WriteStill.*@plt')
awk '/<mock_shot>:/,/^$/' /tmp/obj.dis | grep -E '@plt' | head -4
awk '/<mock_mpr_complete>:/,/^$/' /tmp/mpr.dis | grep -E '@plt'
awk '/<_ZN5MprIf10WriteStillEPNS_15WriteStillParamEPN3MPR9StillInfoEm>:/,/^$/' /tmp/mpr.dis | grep -E '@plt'
echo "expected return addresses: WriteStill libObj+0x$RA_W, SetExifInfo libObj+0x$RA_X (first),"
echo "  ConPutWriteStill libmpr+0x$RA_D, MprIfLog::WriteStill libmpr+0x$RA_L"
[ -n "$RA_W" ] && [ -n "$RA_D" ] && [ -n "$RA_L" ] || { echo "call sites not found"; exit 1; }

M="-E LD_LIBRARY_PATH=/tmp/t/mock"
P="-E LD_PRELOAD=/tmp/t/libnex5nprobe.so"

set +e
step "1a. mocks, no probe: 3 photos"
$Q $M /tmp/t/t_probe 3 > /tmp/1a.out; expect 0 $? "no probe"
tail -1 /tmp/1a.out

step "1b. mocks, probe preloaded, NEX5N_PROBE_LOG=/tmp/probe-1b.log: 3 photos"
rm -f /r/tmp/probe-1b.log
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/probe-1b.log /tmp/t/t_probe 3 > /tmp/1b.out; expect 0 $? "probe on: forwarding invisible"
grep -E 'FAIL|checks' /tmp/1b.out
L=/r/tmp/probe-1b.log
cat $L
has $L '^\[shot\] load pid=[0-9]+ libObj=0x[0-9a-f]+ libmpr=0x[0-9a-f]+ max=50$' "load line with both bases"
[ "$(grep -c '^\[shot\] real .* = libmpr.so+0x' $L)" = 8 ]; expect 0 $? "all 8 real functions found in libmpr.so"
has $L "^\[shot\] W#3 WriteStill ra=libObj.so\+0x$RA_W .* rc=8705 n=1 date=2026-12-13T15:42:03 cat=0 burst=1/1 mmgr=0x81 retpath=0x[0-9a-f]+ max=101 prev=B:.DCIM.100MSDCF.DSC01002.JPG fileno=1002 dir=100 ext=JPG" \
  "WriteStill #3: call site, rc, param fields, the previous photo's file"
has $L "^\[shot\] D#3 WriteStillDone ra=libmpr.so\+0x$RA_D .* err=0x0 res=0x0 entry=0x10064,0x3eb pathp=0x[0-9a-f]+\(=retpath\) path=B:.DCIM.100MSDCF.DSC01003.JPG fileno=1003 dir=100 ext=JPG" \
  "WriteStillDone #3: call site, the written file's number"
has $L "^\[shot\] L#3 LogWriteStill ra=libmpr.so\+0x$RA_L .* mmgr=0x81" "LogWriteStill #3 from inside MprIf::WriteStill"
has $L '^\[shot\] X#6 SetExifInfo .* on=0 area=0x0 rc=102 \| W=3 D=2 L=3 F=0 E=0 R=0 N=0 X=6$' "SetExifInfo #6, running counts"
has $L '^\[shot\] F#1 FlushWriteStill .* rc=17476 p0=0x81 p1=0x1' "FlushWriteStill"
has $L '^\[shot\] E#1 EncodeStill .* rc=21845' "EncodeStill"
has $L '^\[shot\] R#1 SetRemain .* mmgr=0x81 count=245 rc=374' "SetRemainCaptureCount"
has $L '^\[shot\] N#1 ReserveNumbers .* mmgr=0x81 n=3 out=0x[0-9a-f]+ rc=2067' "ReserveEntryNumbers"
has $L "^\[shot\] total WriteStill = 3, libObj.so\+0x$RA_W: 3$" "exit totals: WriteStill 3, all from one call site"
has $L "^\[shot\] total WriteStillDone = 3, libmpr.so\+0x$RA_D: 3$" "exit totals: WriteStillDone 3"
has $L '^\[shot\] total SetExifInfo = 6, libObj.so\+0x[0-9a-f]+: 3, libObj.so\+0x[0-9a-f]+: 3$' "exit totals: SetExifInfo per call site"
has $L ' t=[0-9]+\.[0-9]{3} tid=[0-9]+ at_ra=' "timestamps (monotonic s.ms) and thread ids"

step "1c. NEX5N_PROBE_MAX=1, 25 photos: W lines #1, #11, #21 only; counting goes on"
rm -f /r/tmp/probe-1c.log
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/probe-1c.log -E NEX5N_PROBE_MAX=1 /tmp/t/t_probe 25 > /tmp/1c.out; expect 0 $? "25 photos"
grep -E '^\[shot\] W#' /r/tmp/probe-1c.log | cut -c1-60
[ "$(grep -cE '^\[shot\] W#' /r/tmp/probe-1c.log)" = 3 ] && grep -q '^\[shot\] W#21 ' /r/tmp/probe-1c.log
expect 0 $? "thinned to every 10th call"
has /r/tmp/probe-1c.log '^\[shot\] total WriteStill = 25,' "totals still exact"

step "1d. NEX5N_PROBE_OFF=1: forwards, logs nothing"
rm -f /r/tmp/probe-1d.log
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/probe-1d.log -E NEX5N_PROBE_OFF=1 /tmp/t/t_probe 3 > /tmp/1d.out; expect 0 $? "probe off"
[ ! -e /r/tmp/probe-1d.log ]; expect 0 $? "no log written"

step "1e. NEX5N_LOG (the hook's variable) is the default log"
rm -f /r/tmp/probe-1e.log
$Q $M $P -E NEX5N_LOG=/tmp/probe-1e.log /tmp/t/t_probe 1 > /dev/null; expect 0 $? "1 photo"
has /r/tmp/probe-1e.log '^\[shot\] W#1 WriteStill ' "logged to NEX5N_LOG"

step "1f. a program without libmpr (busybox): loads, silent with a log file"
rm -f /r/tmp/probe-bb.log
$Q $P -E NEX5N_PROBE_LOG=/tmp/probe-bb.log /bin/busybox true; expect 0 $? "busybox runs with the probe"
[ ! -e /r/tmp/probe-bb.log ]; expect 0 $? "no log outside im.elf"
$Q $P -E NEX5N_PROBE_LOG=- /bin/busybox true 2>&1 | grep -q 'real W WriteStill = NOT FOUND'; expect 0 $? "stderr log still works (shell test)"
set -e

step "2. real im.elf: libraries resolve with the probe preloaded (LD_TRACE_LOADED_OBJECTS)"
$Q $P -E LD_TRACE_LOADED_OBJECTS=1 /usr/bin/im.elf 2>&1 | grep -E 'libnex5nprobe|libObj|libmpr|not found' || true
echo "(where libObj.so and libmpr.so are mapped, from qemu -strace:)"
set +e
timeout 60 $Q -strace $P /usr/bin/im.elf 2>&1 | grep -A4 -E 'open\("/usr/lib/lib(Obj|mpr).so"' | grep -E '^[0-9]+ (open|mmap2)' | head -8
step "2b. real im.elf with the probe preloaded, NEX5N_PROBE_LOG=/tmp/probe.log"
rm -f /r/tmp/probe.log
timeout 60 $Q $P -E NEX5N_PROBE_LOG=/tmp/probe.log /usr/bin/im.elf 2>&1 | head -3
echo "--- /tmp/probe.log:"
cat /r/tmp/probe.log || echo "NO LOG"
[ "$(grep -c '^\[shot\] real .* = libmpr.so+0x' /r/tmp/probe.log)" = 8 ]; expect 0 $? "im.elf: all 8 real functions resolved in libmpr.so"
echo "--- libmpr.so's own symbols (file addresses, | 1 = Thumb):"
for s in _ZN5MprIf10WriteStillEPNS_15WriteStillParamEPN3MPR9StillInfoEm \
         _ZNK10MprMonCtrl16ConPutWriteStillEPN5MprIf13Cb_WriteStillE \
         _ZN8MprIfLog10WriteStillEPN5MprIf15WriteStillParamE \
         _ZN5MprIf15FlushWriteStillEPNS_20FlushWriteStillParamE \
         _ZN5MprIf11EncodeStillEPNS_16EncodeStillParamE \
         _ZN5MprIf21SetRemainCaptureCountEmm \
         _ZN5MprIf19ReserveEntryNumbersEmmPN3MPR11EntryNumberE \
         _ZN5MprIf11SetExifInfoEbPN3MPR10BufferAreaE; do
  v=$($NM -D $SYSROOT/usr/lib/libmpr.so | awk -v s=$s '$3 == s {print $1}')
  w=$(printf '%x' $((0x$v | 1)))
  if grep -q "= libmpr.so+0x$w " /r/tmp/probe.log; then r=match; else r=MISMATCH; fails=$((fails+1)); fi
  echo "  $s  0x$w  $r"
done
step "2c. real im.elf with the hook AND the probe preloaded (one LD_PRELOAD, space separated)"
if [ -f /hookbuild/libnex5nhook.so ]; then
  cp /hookbuild/libnex5nhook.so /out/libnex5nhook.so
  rm -f /r/tmp/both.log
  timeout 60 $Q -E "LD_PRELOAD=/tmp/t/libnex5nhook.so /tmp/t/libnex5nprobe.so" -E NEX5N_LOG=/tmp/both.log \
    /usr/bin/im.elf > /dev/null 2>&1
  cat /r/tmp/both.log
  grep -q '^\[nex5n\] load ' /r/tmp/both.log && [ "$(grep -c '^\[shot\] real .* = libmpr.so+0x' /r/tmp/both.log)" = 8 ]
  expect 0 $? "both libraries load and log into the same NEX5N_LOG"
  rm -f /out/libnex5nhook.so
else
  echo "(skipped: no research/tools/build/hook/libnex5nhook.so; run research/hook/build.sh first)"
fi
set -e

step "3. ELF checks: /out/libnex5nprobe.so"
L=/out/libnex5nprobe.so
ls -l $L /out/libnex5nprobe.stripped.so | awk '{print $5, $9}'
arm-linux-gnueabi-size $L
arm-linux-gnueabi-readelf -lW $L | grep -E 'LOAD|GNU_STACK|INTERP'
echo "PT_LOAD count: $(arm-linux-gnueabi-readelf -lW $L | grep -c ' LOAD ')"
arm-linux-gnueabi-readelf -dW $L | grep -E 'NEEDED|SONAME|INIT|FINI|TEXTREL|SYMBOLIC|BIND_NOW|FLAGS'
arm-linux-gnueabi-readelf -VW $L | grep -E 'Version (needs|definition)' || echo "(no symbol versioning)"
arm-linux-gnueabi-readelf -A $L | grep -E 'CPU_arch|ISA_use|FP_arch|ABI_VFP_args|ABI_PCS'
echo "exported:"; $NM -D --defined-only $L | awk '{print "  " $3}'
echo "undefined: $($NM -D --undefined-only $L | awk '{print $2}' | tr '\n' ' ')"
for s in $($NM -D --undefined-only $L | awk '{print $2}'); do
  where=""
  for lib in $SYSROOT/lib/libsonyc.so $SYSROOT/lib/libsonydl.so; do
    $NM -D --defined-only $lib 2>/dev/null | awk '{print $3}' | grep -qx "$s" && where="$where $(basename $lib)"
  done
  echo "  $s ->${where:- NOT FOUND}"
  [ -n "$where" ] || fails=$((fails+1))
done
echo "instructions newer than ARMv6K (movw/movt/Thumb-2/VFP/NEON/dmb): $($OBJDUMP -d $L | awk -F'\t' '{print $3}' \
  | grep -cE '^(movw|movt|ubfx|sbfx|bfi|bfc|rbit|cbz|cbnz|dmb|dsb|isb|v[a-z]+)')"

step "summary"
echo "failed checks: $fails"
exit $fails
