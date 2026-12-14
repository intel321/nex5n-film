#!/bin/sh
# Offline proof of the settings probe under qemu (research/hook/setprobe/README.md). No camera.
#
#   sh research/hook/setprobe/test/run.sh     Git Bash, repo root: runs itself inside nex5n-arm:1
#
# Builds the probe (../build.sh), a mock libObj.so and a test program, then:
#   1. the mocks: the ISO, WB and Creative Style menus, idle polling, backup, a busy model, with
#      and without the probe (forwarding must be invisible: same checks, same checksums); the log's
#      decoding and thinning; the budgets and the line cap; NEX5N_PROBE_MAX / _OFF / NEX5N_LOG; a
#      program without libObj stays silent
#   2. the real im.elf with the probe preloaded (alone, then next to the hook, colon-separated):
#      every candidate's real address, against nm (im.elf stops at /dev/uipc); then lazy binding:
#      libObj's own PLT call to createRequestModelExecuteEvent reaches the probe, and the real
#      function's event decodes as the probe and the hook recipe expect
#   3. ELF checks of the built library
# Outputs in research/tools/build/setprobe (git-ignored).
set -e
if ! command -v arm-linux-gnueabi-gcc >/dev/null 2>&1; then
  export MSYS_NO_PATHCONV=1
  REPO=$(cd "$(dirname "$0")/../../../.." && (pwd -W 2>/dev/null || pwd))
  mkdir -p "$(dirname "$0")/../../../tools/build/setprobe" "$(dirname "$0")/../../../tools/build/hook"
  exec docker run --rm \
    -v "$REPO/research/hook/setprobe:/setprobe:ro" \
    -v "$REPO/research/toolchain:/tc:ro" \
    -v "$REPO/research/tools/sysroot:/sysroot:ro" \
    -v "$REPO/research/tools/build/hook:/hookbuild:ro" \
    -v "$REPO/research/tools/build/setprobe:/out" \
    nex5n-arm:1 sh /setprobe/test/run.sh "$@"
fi

T=/setprobe/test
CC=arm-linux-gnueabi-gcc
OBJDUMP=arm-linux-gnueabi-objdump
NM=arm-linux-gnueabi-nm
Q="sh /tc/qrun.sh"
SYSROOT=/sysroot
COMMON="-march=armv6k -mtune=mpcore -mfloat-abi=soft -Os -Wall -fno-stack-protector \
  -U_FORTIFY_SOURCE -fno-unwind-tables -fno-asynchronous-unwind-tables -I/tc/tests"
LDCOMMON="-nostdlib -Wl,--hash-style=both -Wl,-z,noseparate-code \
  -L$SYSROOT/lib -L$SYSROOT/usr/lib -Wl,-rpath-link=$SYSROOT/lib:$SYSROOT/usr/lib"
OBJSYMS="_ZN8ViewBase19requestModelExecuteEPKcmP9ParamList
_ZN22AbstractUtilityManager30createRequestModelExecuteEventEimP9ParamList
_ZN4View25requestApplicationExecuteEP5Event _ZN12EventManager4pushEP5Event
_ZN8ViewBase12getModelInfoEPKciP9ParamListPKS2_ _ZN13BackupManager10Bkup_WriteEiPKv
_ZN13BackupManager9Bkup_ReadEiPv"
SYMS="$OBJSYMS Backup_write"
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
sh /setprobe/build.sh
rm -rf /out/mock && mkdir -p /out/mock
# mock: Thumb like the real library, PIC, default visibility, exports with odd (Thumb) values
$CC -mthumb $COMMON -fno-ipa-icf -fPIC -shared -Wl,-z,defs -Wl,--use-blx $LDCOMMON -Wl,-soname,libObj.so \
  -o /out/mock/libObj.so $T/mock_obj.c -lsonyc -lgcc -lsonyc
$CC -marm $COMMON -fno-pie -no-pie -nostartfiles -Wl,--dynamic-linker=/lib/libsonyld.so $LDCOMMON \
  -o /out/t_set /tc/tests/crt0.c $T/t_set.c /out/mock/libObj.so -lsonyc -lgcc -lsonyc

step "the mock's own calls to the candidates go through its PLT (as libObj's do)"
$OBJDUMP -d /out/mock/libObj.so > /tmp/obj.dis
nplt=0
for s in _ZN22AbstractUtilityManager30createRequestModelExecuteEventEimP9ParamList \
         _ZN4View25requestApplicationExecuteEP5Event _ZN12EventManager4pushEP5Event \
         _ZN13BackupManager9Bkup_ReadEiPv Backup_write; do
  n=$(grep -cE "bl[x]?[[:space:]].*<$s@plt>" /tmp/obj.dis)
  echo "  $n call(s) via the PLT: $s"
  [ "$n" -gt 0 ] && nplt=$((nplt+1))
done
expect 5 $nplt "the mock's internal calls all go through the PLT"
$OBJDUMP -d /out/t_set > /tmp/t.dis
for s in _ZN8ViewBase19requestModelExecuteEPKcmP9ParamList _ZN8ViewBase12getModelInfoEPKciP9ParamListPKS2_ \
         _ZN13BackupManager10Bkup_WriteEiPKv; do
  echo "  $(grep -cE "bl[x]?[[:space:]].*<$s@plt>" /tmp/t.dis) call(s) via t_set's PLT: $s"
done
a=$(grep -E "blx?[[:space:]].*<_ZN12EventManager4pushEP5Event@plt>" /tmp/obj.dis | awk '{sub(":","",$1); print $1}' | tr '\n' ' ')
echo "EventManager::push call sites in the mock: $a"

M="-E LD_LIBRARY_PATH=/tmp/t/mock"
P="-E LD_PRELOAD=/tmp/t/libnex5nsetprobe.so"

set +e
step "1a. mock, no probe"
$Q $M /tmp/t/t_set > /tmp/1a.out; expect 0 $? "no probe: all checks"
cat /tmp/1a.out

step "1b. mock, probe preloaded, NEX5N_PROBE_LOG=/tmp/set-1b.log"
rm -f /r/tmp/set-1b.log
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/set-1b.log /tmp/t/t_set > /tmp/1b.out; expect 0 $? "probe on: all checks"
cmp -s /tmp/1a.out /tmp/1b.out; expect 0 $? "output identical with and without the probe (args, queue, returns)"
tail -2 /tmp/1b.out
L=/r/tmp/set-1b.log
cat $L
echo "($(wc -l < $L) lines)"
has $L '^\[set\] load pid=[0-9]+ libObj=0x[0-9a-f]+ g_pEvtMgr=libObj.so\+0x[0-9a-f]+ max=2000$' "load line, g_pEvtMgr found"
count $L '^\[set\] real . .* = libObj.so\+0x[0-9a-f]+' 8 "all 8 real functions found (the mock holds Backup_write too)"
# the ISO menu
has $L '^\[set\] R#1 t=[0-9]+\.[0-9]{3} tid=[0-9]+ ra=t_set\+0x[0-9a-f]+ view=21 model=model/CAMERA cmd=0x3f params k1ed=0x11$' \
  "R: ISO 400 from view 21, cmd 0x3f, code 0x11"
has $L '^\[set\] E#1 .* ra=libObj.so\+0x[0-9a-f]+ model=0xb cmd=0x1200b03f \(CAMERA cmd 0x3f\) -> ev=0x11004003 d=2 b=0 k1ed=0x11 k7=0xb k8=0x1200b03f this=0x[0-9a-f]+$' \
  "E: model 0xb, command event 0x1200b03f, the event's id, dest, queue byte, params"
has $L '^\[set\] A#1 .* view=21 mgr=0x[0-9a-f]+ \(=g_pEvtMgr\) ev=0x11004003 d=2 b=0 k1ed=0x11 k7=0xb k8=0x1200b03f$' \
  "A: the view's manager is g_pEvtMgr"
has $L '^\[set\] Q#[0-9]+ .* ra=libObj.so\+0x[0-9a-f]+ mgr=0x[0-9a-f]+ \(=g_pEvtMgr\) ev=0x11004003 d=2 b=0 k1ed=0x11 k7=0xb k8=0x1200b03f k6=0x15$' \
  "Q: the request on the app queue, with the view id (k6)"
has $L '^\[set\] R#2 .* view=21 model=model/CAMERA cmd=0x3f params k1ed=0x0 k1ee=0x0 k1ef=0x0$' "R: ISO AUTO"
has $L '^\[set\] R#3 .* cmd=0x3f params k1ed=0x1a$' "R: ISO 3200"
# white balance
has $L '^\[set\] R#4 .* view=40 model=model/CAMERA cmd=0x12 params k136=0x2$' "R: WB Daylight"
has $L '^\[set\] R#5 .* view=40 .* cmd=0x12 params k136=0xe k13f=0x20$' "R: WB C.Temp 3200 K (0x20 = 32)"
has $L '^\[set\] R#6 .* cmd=0x12 params k136=0xe k13f=0x37$' "R: WB C.Temp 5500 K (0x37 = 55)"
has $L '^\[set\] R#7 .* cmd=0x12 params k136=0xe k139=0x2 k13c=-3 k13f=0x37$' "R: WB with a shift (negative in decimal)"
has $L '^\[set\] E#[0-9]+ .* cmd=0x1200b012 \(CAMERA cmd 0x12\) -> ev=0x11004003 d=2 b=0 k136=0x1 k7=0xb k8=0x1200b012 ' "E: AWB"
# Creative Style
has $L '^\[set\] R#9 .* view=66 model=model/CAMERA cmd=0x26 params k17f=0x6 k182=0x0 k185=0x0 k188=0x0$' "R: Creative Style B/W"
has $L '^\[set\] R#10 .* cmd=0x26 params k17f=0x1 k182=0x1 k185=0x1 k188=-1$' "R: Standard +1 +1 -1"
# busy model, other model, no list
has $L '^\[set\] Q#[0-9]+ .* mgr=0x[0-9a-f]+ ev=0x11004004 d=4 b=0 k1ed=0x14 k7=0xb k8=0x1200b03f k6=0x15$' \
  "Q: the busy model hands the request back (0x11004004, model manager's queue)"
has $L '^\[set\] R#12 .* view=102 model=model/STILL_REC cmd=0x5 params \(no list\)$' "R: no list"
has $L '^\[set\] E#12 .* model=0xf cmd=0x1200f005 -> ev=0x11004003 d=2 b=0 k7=0xf k8=0x1200f005 ' "E: STILL_REC, its own list"
count $L '^\[set\] R#' 12 "R: one line per request"
count $L '^\[set\] E#' 12 "E: one line per event"
count $L '^\[set\] A#' 12 "A: one line per request"
count $L '^\[set\] Q#.* ev=0x11004003 ' 12 "Q: 12 requests"
count $L '^\[set\] Q#' 15 "Q: + 1 bounce + 2 idle lines (one per manager and call site, 400 calls)"
# polling: logged on first calls and changes only
count $L '^\[set\] G#.* model=model/INH_WRAPPER info=0x103 ' 2 "G: 100 identical polls -> 2 lines"
has $L '^\[set\] G#1 .* view=21 model=model/INH_WRAPPER info=0x103 rc=1 in k99=0x0 out k103=0x0$' "G: inputs and outputs"
count $L '^\[set\] G#.* model=model/CAMERA info=0x1ed rc=1 in \(no list\)' 5 "G: 115 ISO polls -> 2 + 3 changes"
has $L '^\[set\] G#[0-9]+ .* info=0x1ed rc=1 in \(no list\) out k1ed=0x11 k1ee=0x0$' "G: ISO 400 read back"
has $L '^\[set\] G#216 .* info=0x1ed rc=4 in k99=0x3 out k1ed=0x1a k1ee=0x3$' "G: fifth argument (stack) forwarded"
# backup
count $L '^\[set\] B#' 22 "B: 42 reads -> 20 + 2 (unchanged rereads not logged)"
has $L '^\[set\] B#42 .* id=0x1070684 data=0x37$' "B: the WB colour temperature, after the write"
has $L '^\[set\] W#1 .* id=0x1070684 data=0x37$' "W: WB view's own write"
has $L '^\[set\] K#[0-9]+ .* mode=0x107 id=0x10705ed data=0x11 rc=0$' "K: the model saves ISO"
has $L '^\[set\] K#[0-9]+ .* mode=0x107 id=0x1070699 data=0x7 rc=-1$' "K: first try fails"
has $L '^\[set\] K#[0-9]+ .* mode=0x87 id=0x1070699 data=0x7 rc=0$' "K: second try (0x87)"
count $L '^\[set\] K#' 6 "K: 6 writes"
has $L '^\[set\] total Q EventManager::push = 413 \(not logged 398\)$' "exit totals"
count $L '' 106 "log lines"

step "1c. 1500 extra requests (70 commands): the budgets stop R, E and Q; forwarding goes on"
rm -f /r/tmp/set-1c.log
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/set-1c.log /tmp/t/t_set 1500 > /tmp/1c.out; expect 0 $? "1500 requests: all checks"
$Q $M /tmp/t/t_set 1500 > /tmp/1c0.out
cmp -s /tmp/1c.out /tmp/1c0.out; expect 0 $? "same output as without the probe"
count /r/tmp/set-1c.log '^\[set\] R#' 250 "R lines: 250 from sites other than the menus (150 of 400 kept for them)"
count /r/tmp/set-1c.log '^\[set\] E#' 300 "E lines (budget)"
count /r/tmp/set-1c.log '^\[set\] A#' 48 "A lines (view 21: 20 first + changes up to 40)"
count /r/tmp/set-1c.log '^\[set\] Q#' 250 "Q lines (budget)"
grep "^\[set\] E#32 " /r/tmp/set-1c.log
has /r/tmp/set-1c.log '^\[set\] E#32 .* \| R=32 E=32 A=31 Q=432 G=216 W=2 B=42 K=6$' "every 32nd E line carries the counts"
n=$(wc -l < /r/tmp/set-1c.log); echo "log lines: $n"
[ "$n" -le 2000 ]; expect 0 $? "at most 2000 lines"
has /r/tmp/set-1c.log '^\[set\] total R requestModelExecute = 1512 \(not logged 1262\)$' "totals still exact"

step "1c2. 100 extra requests, one command, the value changing: each thing's own cap"
rm -f /r/tmp/set-1c2.log
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/set-1c2.log /tmp/t/t_set 100 1 > /tmp/1c2.out; expect 0 $? "100 requests: all checks"
$Q $M /tmp/t/t_set 100 1 > /tmp/1c20.out
cmp -s /tmp/1c2.out /tmp/1c20.out; expect 0 $? "same output as without the probe"
count /r/tmp/set-1c2.log '^\[set\] R#.* cmd=0x100 ' 40 "R: one model + command: 12 first + changes, 40 at most"
count /r/tmp/set-1c2.log '^\[set\] E#.* cmd=0x1200b100 ' 40 "E: likewise"
count /r/tmp/set-1c2.log '^\[set\] A#.* view=21 ' 40 "A: one view: 20 first + changes, 40 at most"
count /r/tmp/set-1c2.log '^\[set\] Q#.* ev=0x11004003 .* k8=0x1200b100 ' 12 "Q: one call site + command: 6 first + changes, 12 at most"

step "1d. NEX5N_PROBE_MAX=40: 40 lines; 99999: still 2000"
rm -f /r/tmp/set-1d.log /r/tmp/set-1d2.log
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/set-1d.log -E NEX5N_PROBE_MAX=40 /tmp/t/t_set 100 > /dev/null; expect 0 $? "max 40"
count /r/tmp/set-1d.log '' 40 "log lines"
tail -1 /r/tmp/set-1d.log
has /r/tmp/set-1d.log '^\[set\] log full: 40 lines, the rest is not logged$' "the last line says why"
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/set-1d2.log -E NEX5N_PROBE_MAX=99999 /tmp/t/t_set 1 > /dev/null
has /r/tmp/set-1d2.log 'max=2000$' "99999 is clamped to 2000"

step "1e. NEX5N_PROBE_OFF=1: forwards, logs nothing"
rm -f /r/tmp/set-1e.log
$Q $M $P -E NEX5N_PROBE_LOG=/tmp/set-1e.log -E NEX5N_PROBE_OFF=1 /tmp/t/t_set > /tmp/1e.out; expect 0 $? "probe off"
cmp -s /tmp/1a.out /tmp/1e.out; expect 0 $? "same output"
[ ! -e /r/tmp/set-1e.log ]; expect 0 $? "no log written"

step "1f. NEX5N_LOG (the hook's variable) is the default log"
rm -f /r/tmp/set-1f.log
$Q $M $P -E NEX5N_LOG=/tmp/set-1f.log /tmp/t/t_set > /dev/null; expect 0 $? "run"
has /r/tmp/set-1f.log '^\[set\] R#1 .* cmd=0x3f params k1ed=0x11$' "logged to NEX5N_LOG"

step "1g. a program without libObj (busybox): loads, silent with a log file"
rm -f /r/tmp/set-bb.log
$Q $P -E NEX5N_PROBE_LOG=/tmp/set-bb.log /bin/busybox true; expect 0 $? "busybox runs with the probe"
[ ! -e /r/tmp/set-bb.log ]; expect 0 $? "no log outside im.elf"
$Q $P -E NEX5N_PROBE_LOG=- /bin/busybox true 2>&1 | grep -q 'real R requestModelExecute = NOT FOUND'; expect 0 $? "stderr log still works (shell test)"
$Q $P -E NEX5N_LOG=- -E NEX5N_PROBE_LOG=- /bin/busybox true 2>&1 | grep -q 'set. load'; expect 0 $? "stage1_live.py's load check ('set. load')"
set -e

step "2. real im.elf: libraries resolve with the probe preloaded (LD_TRACE_LOADED_OBJECTS)"
$Q $P -E LD_TRACE_LOADED_OBJECTS=1 /usr/bin/im.elf 2>&1 | grep -E 'libnex5nsetprobe|libObj|libbackup|not found' || true
set +e
step "2b. real im.elf with the probe preloaded, NEX5N_PROBE_LOG=/tmp/set.log"
rm -f /r/tmp/set.log
timeout 60 $Q $P -E NEX5N_PROBE_LOG=/tmp/set.log /usr/bin/im.elf 2>&1 | head -3
echo "--- /tmp/set.log:"
cat /r/tmp/set.log || echo "NO LOG"
count /r/tmp/set.log '^\[set\] real . .* = libObj.so\+0x' 7 "im.elf: the 7 libObj candidates resolved in libObj.so"
count /r/tmp/set.log '^\[set\] real K Backup_write = libbackup.so\+0x' 1 "im.elf: Backup_write resolved in libbackup.so"
has /r/tmp/set.log '^\[set\] load .* g_pEvtMgr=libObj.so\+0x[0-9a-f]+ ' "im.elf: g_pEvtMgr found"
echo "--- the libraries' own symbols (file addresses, | 1 = Thumb):"
for s in $SYMS g_pEvtMgr; do
  lib=libObj.so; [ $s = Backup_write ] && lib=libbackup.so
  v=$($NM -D $SYSROOT/usr/lib/$lib | awk -v s=$s '$3 == s {print $1}')
  w=$(printf '%x' $((0x$v | 1)))
  [ $s = g_pEvtMgr ] && w=$(printf '%x' $((0x$v)))
  if grep -q "= $lib+0x$w\( \|$\)\|g_pEvtMgr=$lib+0x$w " /r/tmp/set.log; then r=match; else r=MISMATCH; fails=$((fails+1)); fi
  echo "  $lib+0x$w  $r  $s"
done
step "2c. real im.elf with the hook AND the probe: LD_PRELOAD=/tmp/t/libnex5nhook.so:/tmp/t/libnex5nsetprobe.so"
if [ -f /hookbuild/libnex5nhook.so ]; then
  cp /hookbuild/libnex5nhook.so /out/libnex5nhook.so
  rm -f /r/tmp/both.log
  timeout 60 $Q -E "LD_PRELOAD=/tmp/t/libnex5nhook.so:/tmp/t/libnex5nsetprobe.so" -E NEX5N_LOG=/tmp/both.log \
    /usr/bin/im.elf > /dev/null 2>&1
  cat /r/tmp/both.log
  grep -q '^\[nex5n\] load ' /r/tmp/both.log && [ "$(grep -c '^\[set\] real . .* = lib[a-zA-Z]*.so+0x' /r/tmp/both.log)" = 8 ]
  expect 0 $? "both libraries load (colon-separated) and log into the same NEX5N_LOG"
  rm -f /out/libnex5nhook.so
else
  echo "(skipped: no research/tools/build/hook/libnex5nhook.so; run research/hook/build.sh first)"
fi
step "2d. real im.elf, lazy binding: libObj's own PLT call to createRequestModelExecuteEvent reaches the probe"
$CC -marm $COMMON -fPIC -shared -Wl,-z,defs $LDCOMMON -o /out/gotcheck.so $T/gotcheck.c -lsonydl -lsonyc -lgcc
SLOTS=""
for s in $OBJSYMS; do      # createRequestModelExecuteEvent's slot first: gotcheck shows it again after
  x=$(arm-linux-gnueabi-readelf -rW $SYSROOT/usr/lib/libObj.so | awk -v s=$s '$3 == "R_ARM_JUMP_SLOT" && $5 == s {print $1}')
  case $s in *createRequestModelExecuteEvent*) SLOTS="$x $SLOTS" ;; *) SLOTS="$SLOTS $x" ;; esac
done
echo "libObj's jump slots for the seven:$SLOTS"
echo "requestModelExecute's call (0x5244ec), its veneer (0x524f04, ARM) and the PLT entry it enters:"
$OBJDUMP -d -M force-thumb --start-address=0x5244ec --stop-address=0x5244f0 $SYSROOT/usr/lib/libObj.so | tail -1
python3 -c "
import struct; d=open('$SYSROOT/usr/lib/libObj.so','rb').read(); w=struct.unpack_from('<I',d,0x524f04)[0]
o=w&0xffffff; o-=(1<<24) if o&0x800000 else 0; print('  0x524f04: %08x  b 0x%x' % (w, 0x524f04+8+4*o))"
$OBJDUMP -D -b binary -marm --start-address=0xe2e9c --stop-address=0xe2ea8 $SYSROOT/usr/lib/libObj.so | tail -3
rm -f /r/tmp/got.log
timeout 60 $Q -E "LD_PRELOAD=/tmp/t/libnex5nsetprobe.so /tmp/t/gotcheck.so" -E "GOTCHECK_SLOTS=$SLOTS" \
  -E GOTCHECK_PLT=e2e9c -E NEX5N_PROBE_LOG=/tmp/got.log /usr/bin/im.elf 2>&1 | grep '^gotcheck' > /tmp/got.txt
cat /tmp/got.txt
grep '^\[set\] [A-Z]#' /r/tmp/got.log
count /tmp/got.txt '^gotcheck: before libObj\+0x[0-9a-f]+ -> libObj.so:' 7 "before the first call: all 7 slots at libObj's lazy-binding stub"
has /tmp/got.txt 'via libObj.s PLT: id=0x11004003 dest=2 queue=0 refcount=1 list=ours$' \
  "the real function: Event 0x11004003, dest 2, queue byte 0, our list"
has /tmp/got.txt '^gotcheck:   param key=0x1ed type=1 value=0x11$' "  our PrmNumber (type 1, value at +0xc)"
has /tmp/got.txt '^gotcheck:   param key=0x7 type=1 value=0xb$' "  key 7 = the model id"
has /tmp/got.txt '^gotcheck:   param key=0x8 type=1 value=0x1200b03f$' "  key 8 = the command event"
has /tmp/got.txt '^gotcheck: after libObj\+0xcdea7c -> libnex5nsetprobe.so:_ZN22AbstractUtilityManager30createRequestModelExecuteEventEimP9ParamList$' \
  "the loader bound libObj's slot to the probe"
has /r/tmp/got.log '^\[set\] E#1 .* ra=gotcheck.so\+0x[0-9a-f]+ model=0xb cmd=0x1200b03f \(CAMERA cmd 0x3f\) -> ev=0x11004003 d=2 b=0 k1ed=0x11 k7=0xb k8=0x1200b03f this=0x0$' \
  "the probe decoded the real event"
timeout 60 $Q -E "LD_PRELOAD=/tmp/t/gotcheck.so" -E "GOTCHECK_SLOTS=$SLOTS" -E GOTCHECK_PLT=e2e9c \
  /usr/bin/im.elf 2>&1 | grep '^gotcheck: after' > /tmp/got0.txt
cat /tmp/got0.txt
has /tmp/got0.txt '^gotcheck: after libObj\+0xcdea7c -> libObj.so:_ZN22AbstractUtilityManager30createRequestModelExecuteEventEimP9ParamList$' \
  "control, without the probe: bound to libObj itself"
set -e

step "3. ELF checks: /out/libnex5nsetprobe.so"
L=/out/libnex5nsetprobe.so
ls -l $L /out/libnex5nsetprobe.stripped.so | awk '{print $5, $9}'
arm-linux-gnueabi-readelf -lW $L | grep -E 'LOAD|GNU_STACK|INTERP'
echo "PT_LOAD count: $(arm-linux-gnueabi-readelf -lW $L | grep -c ' LOAD ')"
arm-linux-gnueabi-readelf -dW $L | grep -E 'NEEDED|SONAME|TEXTREL|SYMBOLIC|BIND_NOW|FLAGS'
arm-linux-gnueabi-readelf -VW $L | grep -E 'Version (needs|definition)' || echo "(no symbol versioning)"
arm-linux-gnueabi-readelf -A $L | grep -E 'CPU_arch|ISA_use|FP_arch|ABI_VFP_args'
$NM -D --defined-only $L | awk '{print $3}' | sort > /tmp/exp.txt
echo "$SYMS" | tr ' ' '\n' | grep . | sort > /tmp/want.txt
echo "exported: $(wc -l < /tmp/exp.txt) symbols"
cmp -s /tmp/exp.txt /tmp/want.txt; expect 0 $? "exports are exactly the eight wrapped names"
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
