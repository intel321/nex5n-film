#!/bin/sh
# Run every offline proof under qemu with Sony's loader and libc. Runs INSIDE
# nex5n-arm:1 after build.sh (outputs in /out, appear as /tmp/t in the chroot).
TC=$(cd "$(dirname "$0")/.." && pwd)
Q="sh $TC/qrun.sh"
step() { printf '\n=== %s\n' "$*"; }

step "1. stock busybox, Sony loader + libc: echo / uname / ls / sh"
$Q /bin/busybox echo hello from sony busybox; echo "rc=$?"
$Q /bin/busybox uname -srm
$Q /bin/busybox ls /lib
$Q /bin/busybox sh -c 'echo ash ok, pid $$'

step "2. ldd equivalent (LD_TRACE_LOADED_OBJECTS) for busybox"
$Q -E LD_TRACE_LOADED_OBJECTS=1 /bin/busybox

step "a. freestanding preload (raw syscall, DT_INIT + .init_array)"
$Q -E LD_PRELOAD=/tmp/t/libfree.so /bin/busybox echo hello; echo "rc=$?"

step "b. libsonyc preload interposing fputs (+ counting write)"
$Q -E LD_PRELOAD=/tmp/t/libhook.so /bin/busybox echo hello world; echo "rc=$?"

step "b2. two preloads (':' or ' ' separated)"
$Q -E LD_PRELOAD=/tmp/t/libfree.so:/tmp/t/libhook.so /bin/busybox echo two; echo "rc=$?"

step "b3. preload paths must be absolute; a missing one is FATAL"
$Q -E LD_PRELOAD=libfree.so -E LD_LIBRARY_PATH=/tmp/t /bin/busybox echo bare-name; echo "rc=$?"
$Q -E LD_PRELOAD=/tmp/t/missing.so /bin/busybox echo missing; echo "rc=$?"

step "c. executable on libsonyc (exit status 7 expected)"
$Q -E HELLO=from-env /tmp/t/hello one "two words"; echo "rc=$?"

step "c2. Thumb-1 build of the same program, libhook.so preloaded (Thumb caller -> ARM hook)"
$Q -E LD_PRELOAD=/tmp/t/libhook.so /tmp/t/hello-thumb thumb 2>&1; echo "rc=$?"

step "d. preload into im.elf: our constructor runs, im.elf stops at /dev/uipc (no devices here)"
timeout 60 $Q -E LD_PRELOAD=/tmp/t/libfree.so /usr/bin/im.elf 2>&1 | head -5

step "e. LD_BIND_NOW=1 with im.elf aborts: libObj.so imports a symbol nothing defines"
timeout 60 $Q -E LD_BIND_NOW=1 /usr/bin/im.elf 2>&1 | head -3

step "ELF properties of the outputs"
cd /out
for f in libfree.so libhook.so hello hello-thumb; do
  echo "--- $f"
  arm-linux-gnueabi-readelf -h $f | grep -E 'Type|Flags'
  arm-linux-gnueabi-readelf -lW $f | grep -E 'LOAD|INTERP|interpreter'
  arm-linux-gnueabi-readelf -dW $f | grep -E 'NEEDED|INIT|FINI|HASH|TEXTREL|VER'
  arm-linux-gnueabi-readelf -VW $f | grep -E 'Version (needs|definition)' || echo "  (no symbol versioning)"
  arm-linux-gnueabi-readelf -A $f | grep -E 'CPU_arch|ISA_use|FP_arch|VFP_args|ABI_PCS|align'
  echo "  undefined: $(arm-linux-gnueabi-nm -D --undefined-only $f | awk '{print $2}' | tr '\n' ' ')"
done
