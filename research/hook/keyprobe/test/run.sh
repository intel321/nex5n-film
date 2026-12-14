#!/bin/sh
# Offline proof of the key probe under qemu (research/hook/keyprobe/README.md). No camera.
#
#   sh research/hook/keyprobe/test/run.sh     Git Bash, repo root: runs itself inside nex5n-arm:1
#
# Builds the probe (../build.sh), a mock libObj.so and a test program, then:
#   1. the mocks: keys, the wheel, views, other producers, with and without the probe (forwarding
#      must be invisible: same checks, same checksums); the log's decoding and thinning; the line
#      cap; NEX5N_PROBE_MAX / _OFF / NEX5N_LOG; a program without libObj stays silent
#   2. the real im.elf with the probe preloaded (alone, then next to the hook, colon-separated):
#      every candidate's real address in libObj.so, against nm (im.elf stops at /dev/uipc)
#   3. ELF checks of the built library
# Outputs in research/tools/build/keyprobe (git-ignored).
set -e
if ! command -v arm-linux-gnueabi-gcc >/dev/null 2>&1; then
  export MSYS_NO_PATHCONV=1
  REPO=$(cd "$(dirname "$0")/../../../.." && (pwd -W 2>/dev/null || pwd))
  mkdir -p "$(dirname "$0")/../../../tools/build/keyprobe" "$(dirname "$0")/../../../tools/build/hook"
  exec docker run --rm \
    -v "$REPO/research/hook/keyprobe:/keyprobe:ro" \
    -v "$REPO/research/toolchain:/tc:ro" \
    -v "$REPO/research/tools/sysroot:/sysroot:ro" \
    -v "$REPO/research/tools/build/hook:/hookbuild:ro" \
    -v "$REPO/research/tools/build/keyprobe:/out" \
    nex5n-arm:1 sh /keyprobe/test/run.sh "$@"
fi

T=/keyprobe/test
CC=arm-linux-gnueabi-gcc
OBJDUMP=arm-linux-gnueabi-objdump
NM=arm-linux-gnueabi-nm
Q="sh /tc/qrun.sh"
SYSROOT=/sysroot
COMMON="-march=armv6k -mtune=mpcore -mfloat-abi=soft -Os -Wall -fno-stack-protector \
  -U_FORTIFY_SOURCE -fno-unwind-tables -fno-asynchronous-unwind-tables -I/tc/tests"
LDCOMMON="-nostdlib -Wl,--hash-style=both -Wl,-z,noseparate-code \
  -L$SYSROOT/lib -L$SYSROOT/usr/lib -Wl,-rpath-link=$SYSROOT/lib:$SYSROOT/usr/lib"
SYMS="_ZN22AbstractUtilityManager9pushEventEP5Event _ZN12EventManager4pushEP5Event _ZN5EventC1Emhh
_ZN10InfraInput11SetCallbackEPiPFviP16_InfraInputEventE _ZN10InfraInput15SetEventKeyListEiP18_InfraInputKeyListi
_ZN10InfraInput14GetEventStatusEiiP16_InfraInputEvent
_Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiiiP5Event
_Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiiii
_Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiii
_ZN8ViewBase8openViewEPKci _ZN8ViewBase9closeViewEPKc _ZN9IdSoTable3addEiPKcS1_"
step() { printf '\n=== %s\n' "$*"; }
fails=0
expect() {  # expect <wanted rc> <got rc> <what>
  if [ "$1" = "$2" ]; then echo "--> $3: ok"; else echo "--> $3: FAIL (rc $2)"; fails=$((fails+1)); fi
}
has() {     # has <file> <extended regex> <what>
  if grep -qE -e "$2" "$1"; then echo "--> $3: ok"; else echo "--> $3: FAIL (no /$2/)"; fails=$((fails+1)); fi
}
hasnt() {
  if grep -qE -e "$2" "$1"; then echo "--> $3: FAIL (/$2/ present)"; fails=$((fails+1)); else echo "--> $3: ok"; fi
}
count() {   # count <file> <extended regex> <wanted> <what>
  c=$(grep -cE -e "$2" "$1")
  if [ "$c" = "$3" ]; then echo "--> $4: ok ($c)"; else echo "--> $4: FAIL ($c, want $3)"; fails=$((fails+1)); fi
}

step "build"
sh /keyprobe/build.sh
rm -rf /out/mock && mkdir -p /out/mock
# mock: Thumb like the real library, PIC, default visibility, exports with odd (Thumb) values
$CC -mthumb $COMMON -fno-ipa-icf -fPIC -shared -Wl,-z,defs -Wl,--use-blx $LDCOMMON -Wl,-soname,libObj.so \
  -o /out/mock/libObj.so $T/mock_obj.c -lsonyc -lgcc
$CC -marm $COMMON -fno-pie -no-pie -nostartfiles -Wl,--dynamic-linker=/lib/libsonyld.so $LDCOMMON \
  -o /out/t_keys /tc/tests/crt0.c $T/t_keys.c /out/mock/libObj.so -lsonyc -lgcc

step "the mock's own calls to the twelve go through its PLT (as libObj's do)"
$OBJDUMP -d /out/mock/libObj.so > /tmp/obj.dis
nplt=0
for s in $SYMS; do
  n=$(grep -cE "bl[x]?[[:space:]].*<$s@plt>" /tmp/obj.dis)
  echo "  $n call(s) via the PLT: $s"
  [ "$n" -gt 0 ] && nplt=$((nplt+1))
done
expect 12 $nplt "all twelve called through the PLT"
a=$(grep -E "blx?[[:space:]].*<_ZN22AbstractUtilityManager9pushEventEP5Event@plt>" /tmp/obj.dis | head -1 | awk '{sub(":","",$1); print $1}')
RA_P=$(printf '%x' $((0x$a + 5)))     # Thumb blx (4 bytes) + 1
echo "pushEvent's return address in the mock: libObj.so+0x$RA_P"

M="-E LD_LIBRARY_PATH=/tmp/t/mock"
P="-E LD_PRELOAD=/tmp/t/libnex5nkeyprobe.so"

set +e
step "1a. mock, no probe"
$Q $M /tmp/t/t_keys > /tmp/1a.out; expect 0 $? "no probe: all checks"
tail -2 /tmp/1a.out

step "1b. mock, probe preloaded, NEX5N_PROBE_LOG=/tmp/key-1b.log"
rm -f /r/tmp/key-1b.log
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/key-1b.log /tmp/t/t_keys > /tmp/1b.out; expect 0 $? "probe on: all checks"
cmp -s /tmp/1a.out /tmp/1b.out; expect 0 $? "output identical with and without the probe (args, queue, returns)"
tail -2 /tmp/1b.out
L=/r/tmp/key-1b.log
cat $L
echo "($(wc -l < $L) lines)"
has $L '^\[key\] load pid=[0-9]+ libObj=0x[0-9a-f]+ max=2000$' "load line"
count $L '^\[key\] real . .* = libObj.so\+0x[0-9a-f]+' 12 "all 12 real functions found in libObj.so"
has $L '^\[key\] S#1 .* cb=libObj.so\+0x[0-9a-f]+ id=0 rc=1$' "S: InputService's callback and its id"
has $L '^\[key\] K#1 .* id=0 list=libObj.so\+0x[0-9a-f]+ n=13 rc=1$' "K: key list header"
has $L '^\[key\] K#1 .* \[0\] 0x1f1>0x15010010 0x1f1>0x15010020 0xa7>0x15010030 0x2>0x15010040 0x1f7>0x15010050 0x1f0>0x15010060$' \
  "K: key code > event id pairs"
has $L '^\[key\] K#2 .* \[0\] 0x10000004>0x15070070 0x10000003>0x15070080$' "K: the wheel's list"
has $L "^\[key\] P#1 t=[0-9]+\.[0-9]{3} tid=[0-9]+ ra=libObj.so\+0x$RA_P ev=0x15010092 UP.press d=4 k1f=0x0$" \
  "P: UP pressed, its call site, dest 4, ex_info"
count $L '^\[key\] P#.* UP.repeat .* run=' 3 "P: 10 repeats, 3 logged"
has $L '^\[key\] P#12 .* ev=0x15010091 UP.release d=4 k1f=0x0 \(after a run of 10 repeats\)$' "P: release says how long the run was"
has $L '^\[key\] P#15 .* ev=0x150100d2 DELETE.press d=4 k1f=0x5$' "P: DELETE with ex_info 5"
has $L '^\[key\] P#19 .* ev=0x15070070 WHEEL_R d=4 k1a=0x1 k1b=0x0 k1f=0x0$' "P: wheel right, one notch"
has $L '^\[key\] P#20 .* ev=0x15070070 WHEEL_R d=4 k1a=0x2 ' "P: wheel right, 2 notches"
has $L '^\[key\] P#21 .* ev=0x15070080 WHEEL_L ' "P: wheel left"
count $L '^\[key\] P#' 14 "P: 21 key events, 7 repeats thinned"
has $L '^\[key\] B#1 .* vm=1 view=102 type=0 a=0x11 b=0x22 c=0x33 ev=0x15010092 UP.press d=4 k1f=0x0$' \
  "B: the shooting view (102) took UP"
hasnt $L '^\[key\] B#.* MENU' "B: no line for MENU (the view didn't take it)"
count $L '^\[key\] B#' 16 "B: one line per event a view took"
has $L '^\[key\] G#1 .* id=0 ev=0x15010090 UP rc=1 out=0x15010090,0x0,1,-1,0x0,0x0$' "G: UP held"
has $L '^\[key\] G#2 .* ev=0x15010090 UP rc=0 ' "G: UP released (status changed: logged)"
count $L '^\[key\] Q#' 5 "Q: first 2 from inside pushEvent, first 2 timers, 1 key-like from elsewhere"
has $L '^\[key\] Q#72 .* ev=0x15010092 UP.press d=2 mgr=0x[0-9a-f]+$' "Q: key-like event pushed by another producer"
has $L '^\[key\] C#[0-9]+ .* ev=0x15010092 UP.press d=2,0$' "C: key-like event created elsewhere"
count $L '^\[key\] C#' 22 "C: key-like ids (the mock's input site isn't the camera's, so all 21, + 1 from elsewhere)"
count $L '^\[key\] T#' 3 "T: the 3 views, not the model"
has $L '^\[key\] T#2 .* id=102 so=viewStlRecClassic.so ViewStlRecClassicToInstance$' "T: view id <-> library"
has $L '^\[key\] O#1 .* name=view/STL_REC_CLASSIC arg=0 from=101 rc=0xb00$' "O: openView name, caller view"
has $L '^\[key\] X#1 .* name=view/STL_REC_CLASSIC from=101 rc=0xc53$' "X: closeView"
has $L '^\[key\] V#1 .* vm=1 id=102 type=4 -10,-10,-1,3$' "V: view 102 loads"
has $L '^\[key\] W#1 .* vm=0 id=7 type=2 1,2,3$' "W"
has $L '^\[key\] total P pushEvent = 21 \(not logged 7\)' "exit totals"

step "1c. 1500 extra presses: the budgets stop P, B and C; forwarding goes on"
rm -f /r/tmp/key-1c.log
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/key-1c.log /tmp/t/t_keys 1500 > /tmp/1c.out; expect 0 $? "1500 presses: all checks"
$Q $M /tmp/t/t_keys 1500 > /tmp/1c0.out
cmp -s /tmp/1c.out /tmp/1c0.out; expect 0 $? "same output as without the probe"
count /r/tmp/key-1c.log '^\[key\] P#' 1100 "P lines (budget)"
count /r/tmp/key-1c.log '^\[key\] B#' 600 "B lines (budget)"
count /r/tmp/key-1c.log '^\[key\] C#' 100 "C lines (budget)"
n=$(wc -l < /r/tmp/key-1c.log); echo "log lines: $n"
[ "$n" -le 2000 ]; expect 0 $? "at most 2000 lines"
has /r/tmp/key-1c.log '^\[key\] total P pushEvent = 3021 ' "totals still exact"

step "1d. NEX5N_PROBE_MAX=40: 40 lines; 99999: still 2000"
rm -f /r/tmp/key-1d.log /r/tmp/key-1d2.log
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/key-1d.log -E NEX5N_PROBE_MAX=40 /tmp/t/t_keys 100 > /dev/null; expect 0 $? "max 40"
count /r/tmp/key-1d.log '' 40 "log lines"
tail -1 /r/tmp/key-1d.log
has /r/tmp/key-1d.log '^\[key\] log full: 40 lines, the rest is not logged$' "the last line says why"
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/key-1d2.log -E NEX5N_PROBE_MAX=99999 /tmp/t/t_keys 1 > /dev/null
has /r/tmp/key-1d2.log 'max=2000$' "99999 is clamped to 2000"

step "1e. NEX5N_PROBE_OFF=1: forwards, logs nothing"
rm -f /r/tmp/key-1e.log
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/key-1e.log -E NEX5N_PROBE_OFF=1 /tmp/t/t_keys > /tmp/1e.out; expect 0 $? "probe off"
cmp -s /tmp/1a.out /tmp/1e.out; expect 0 $? "same output"
[ ! -e /r/tmp/key-1e.log ]; expect 0 $? "no log written"

step "1f. NEX5N_LOG (the hook's variable) is the default log"
rm -f /r/tmp/key-1f.log
$Q $M $P -E NEX5N_LOG=/tmp/key-1f.log /tmp/t/t_keys > /dev/null; expect 0 $? "run"
has /r/tmp/key-1f.log '^\[key\] P#1 .* UP.press' "logged to NEX5N_LOG"

step "1g. a program without libObj (busybox): loads, silent with a log file"
rm -f /r/tmp/key-bb.log
$Q $P -E NEX5N_PROBE_LOG=/tmp/key-bb.log /bin/busybox true; expect 0 $? "busybox runs with the probe"
[ ! -e /r/tmp/key-bb.log ]; expect 0 $? "no log outside im.elf"
$Q $P -E NEX5N_PROBE_LOG=- /bin/busybox true 2>&1 | grep -q 'real P pushEvent = NOT FOUND'; expect 0 $? "stderr log still works (shell test)"
set -e

step "2. real im.elf: libraries resolve with the probe preloaded (LD_TRACE_LOADED_OBJECTS)"
$Q $P -E LD_TRACE_LOADED_OBJECTS=1 /usr/bin/im.elf 2>&1 | grep -E 'libnex5nkeyprobe|libObj|not found' || true
set +e
step "2b. real im.elf with the probe preloaded, NEX5N_PROBE_LOG=/tmp/key.log"
rm -f /r/tmp/key.log
timeout 60 $Q $P -E NEX5N_PROBE_LOG=/tmp/key.log /usr/bin/im.elf 2>&1 | head -3
echo "--- /tmp/key.log:"
cat /r/tmp/key.log || echo "NO LOG"
count /r/tmp/key.log '^\[key\] real . .* = libObj.so\+0x' 12 "im.elf: all 12 real functions resolved in libObj.so"
echo "--- libObj.so's own symbols (file addresses, | 1 = Thumb):"
for s in $SYMS; do
  v=$($NM -D $SYSROOT/usr/lib/libObj.so | awk -v s=$s '$3 == s {print $1}')
  w=$(printf '%x' $((0x$v | 1)))
  if grep -q "= libObj.so+0x$w\( \|$\)" /r/tmp/key.log; then r=match; else r=MISMATCH; fails=$((fails+1)); fi
  echo "  0x$w  $r  $s"
done
step "2c. real im.elf with the hook AND the probe: LD_PRELOAD=/tmp/t/libnex5nhook.so:/tmp/t/libnex5nkeyprobe.so"
if [ -f /hookbuild/libnex5nhook.so ]; then
  cp /hookbuild/libnex5nhook.so /out/libnex5nhook.so
  rm -f /r/tmp/both.log
  timeout 60 $Q -E "LD_PRELOAD=/tmp/t/libnex5nhook.so:/tmp/t/libnex5nkeyprobe.so" -E NEX5N_LOG=/tmp/both.log \
    /usr/bin/im.elf > /dev/null 2>&1
  cat /r/tmp/both.log
  grep -q '^\[nex5n\] load ' /r/tmp/both.log && [ "$(grep -c '^\[key\] real . .* = libObj.so+0x' /r/tmp/both.log)" = 12 ]
  expect 0 $? "both libraries load (colon-separated) and log into the same NEX5N_LOG"
  rm -f /out/libnex5nhook.so
else
  echo "(skipped: no research/tools/build/hook/libnex5nhook.so; run research/hook/build.sh first)"
fi
step "2d. real im.elf, lazy binding: libObj's own PLT call to Event::Event reaches the probe"
$CC -marm $COMMON -fPIC -shared -Wl,-z,defs $LDCOMMON -o /out/gotcheck.so $T/gotcheck.c -lsonydl -lsonyc -lgcc
SLOTS=""
for s in $SYMS; do
  SLOTS="$SLOTS $(arm-linux-gnueabi-readelf -rW $SYSROOT/usr/lib/libObj.so | awk -v s=$s '$3 == "R_ARM_JUMP_SLOT" && $5 == s {print $1}')"
done
echo "libObj's jump slots for the twelve:$SLOTS"
echo "InputService's call (0x2b5d54) and the PLT stub it enters:"
$OBJDUMP -d -M force-thumb --start-address=0x2b5d54 --stop-address=0x2b5d58 $SYSROOT/usr/lib/libObj.so | tail -1
$OBJDUMP -d --start-address=0xe2a2c --stop-address=0xe2a38 $SYSROOT/usr/lib/libObj.so | tail -3
rm -f /r/tmp/got.log
timeout 60 $Q -E "LD_PRELOAD=/tmp/t/libnex5nkeyprobe.so /tmp/t/gotcheck.so" -E "GOTCHECK_SLOTS=$SLOTS" \
  -E GOTCHECK_PLT=e2a2c -E NEX5N_PROBE_LOG=/tmp/got.log /usr/bin/im.elf 2>&1 | grep '^gotcheck' > /tmp/got.txt
cat /tmp/got.txt
grep '^\[key\] C#' /r/tmp/got.log
count /tmp/got.txt '^gotcheck: before libObj\+0x[0-9a-f]+ -> libObj.so:' 12 "before the first call: all 12 slots at libObj's lazy-binding stub"
has /tmp/got.txt 'returned this, id=0x15010092 dest=4 refcount=1$' "the real Event::Event built the event"
has /tmp/got.txt '^gotcheck: after libObj\+0xcde960 -> libnex5nkeyprobe.so:_ZN5EventC1Emhh$' "the loader bound libObj's slot to the probe"
has /r/tmp/got.log '^\[key\] C#1 .* ra=gotcheck.so\+0x[0-9a-f]+ ev=0x15010092 UP.press d=4,1$' "the probe logged the call"
timeout 60 $Q -E "LD_PRELOAD=/tmp/t/gotcheck.so" -E "GOTCHECK_SLOTS=$SLOTS" -E GOTCHECK_PLT=e2a2c \
  /usr/bin/im.elf 2>&1 | grep '^gotcheck: after' > /tmp/got0.txt
cat /tmp/got0.txt
has /tmp/got0.txt '^gotcheck: after libObj\+0xcde960 -> libObj.so:_ZN5EventC1Emhh$' "control, without the probe: bound to libObj itself"
set -e

step "3. ELF checks: /out/libnex5nkeyprobe.so"
L=/out/libnex5nkeyprobe.so
ls -l $L /out/libnex5nkeyprobe.stripped.so | awk '{print $5, $9}'
arm-linux-gnueabi-readelf -lW $L | grep -E 'LOAD|GNU_STACK|INTERP'
echo "PT_LOAD count: $(arm-linux-gnueabi-readelf -lW $L | grep -c ' LOAD ')"
arm-linux-gnueabi-readelf -dW $L | grep -E 'NEEDED|SONAME|TEXTREL|SYMBOLIC|BIND_NOW|FLAGS'
arm-linux-gnueabi-readelf -VW $L | grep -E 'Version (needs|definition)' || echo "(no symbol versioning)"
arm-linux-gnueabi-readelf -A $L | grep -E 'CPU_arch|ISA_use|FP_arch|ABI_VFP_args'
$NM -D --defined-only $L | awk '{print $3}' | sort > /tmp/exp.txt
echo "$SYMS" | tr ' ' '\n' | grep . | sort > /tmp/want.txt
echo "exported: $(wc -l < /tmp/exp.txt) symbols"
cmp -s /tmp/exp.txt /tmp/want.txt; expect 0 $? "exports are exactly the twelve wrapped names"
[ "$(arm-linux-gnueabi-readelf -dW $L | grep NEEDED | grep -cvE 'libsony(c|dl)\.so')" = 0 ]; expect 0 $? "NEEDED: libsonyc/libsonydl only"
echo "undefined: $($NM -D --undefined-only $L | awk '{print $2}' | tr '\n' ' ')"
for s in $($NM -D --undefined-only $L | awk '{print $2}'); do
  where=""
  for lib in $SYSROOT/lib/libsonyc.so $SYSROOT/lib/libsonydl.so; do
    $NM -D --defined-only $lib 2>/dev/null | awk '{print $3}' | grep -qx "$s" && where="$where $(basename $lib)"
  done
  [ -n "$where" ] || { echo "  $s -> NOT FOUND"; fails=$((fails+1)); }
done
v7=$($OBJDUMP -d $L | awk -F'\t' '{print $3}' | grep -cE '^(movw|movt|ubfx|sbfx|bfi|bfc|rbit|cbz|cbnz|dmb|dsb|isb|v[a-z]+)' || true)
echo "instructions newer than ARMv6K (movw/movt/Thumb-2/VFP/NEON/dmb): $v7"
expect 0 $v7 "ARMv6K only"

step "summary"
echo "failed checks: $fails"
exit $fails
