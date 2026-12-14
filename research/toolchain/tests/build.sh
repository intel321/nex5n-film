#!/bin/sh
# Build the test libraries and executable for the NEX-5N. Runs INSIDE
# nex5n-arm:1 with the sysroot at /sysroot and outputs to /out
# (research/tools/build). Nothing from Debian's glibc is linked: -nostdlib,
# then Sony's libs from the sysroot, plus static libgcc for helpers.
set -e
SRC=$(cd "$(dirname "$0")" && pwd)
SYSROOT=${SYSROOT:-/sysroot}
OUT=${OUT:-/out}
CC=arm-linux-gnueabi-gcc
mkdir -p "$OUT"

# Code generation: ARM state (not Thumb), ARMv6K (ARM11 MPCore), soft float
# (the camera's libs pass floats in core registers). -Os also keeps glibc's
# header inlines (which poke at glibc's FILE) out. No stack protector or
# fortify: libsonyc has no __stack_chk_* / __*_chk.
CFLAGS="-marm -march=armv6k -mtune=mpcore -mfloat-abi=soft -Os -Wall \
  -fno-stack-protector -U_FORTIFY_SOURCE \
  -fno-unwind-tables -fno-asynchronous-unwind-tables"

# Linking: Sony's loader is NetBSD ld.elf_so-derived and wants exactly two
# PT_LOADs (-z noseparate-code); DT_HASH and DT_GNU_HASH both work, emit both.
# -z defs makes any symbol libsonyc lacks (stdout, __errno_location,
# __stack_chk_fail, __assert_fail...) a link error instead of a runtime one.
LDCOMMON="-nostdlib -Wl,--hash-style=both -Wl,-z,noseparate-code \
  -L$SYSROOT/lib -L$SYSROOT/usr/lib -Wl,-rpath-link=$SYSROOT/lib:$SYSROOT/usr/lib"
SHARED="-fPIC -shared -Wl,-z,defs $LDCOMMON"
EXEC="-fno-pie -no-pie -nostartfiles -Wl,--dynamic-linker=/lib/libsonyld.so $LDCOMMON"

set -x
# a. no libc at all; ctor_dtinit becomes DT_INIT, the other ctor .init_array
$CC $CFLAGS -ffreestanding $SHARED -Wl,-init=ctor_dtinit \
    -o "$OUT/libfree.so" "$SRC/freestanding.c"
# b. libsonyc + libsonydl, interposes fputs
$CC $CFLAGS $SHARED -o "$OUT/libhook.so" "$SRC/hook.c" -lsonydl -lsonyc -lgcc
# c. executable on libsonyc with our own start code
$CC $CFLAGS $EXEC -o "$OUT/hello" "$SRC/crt0.c" "$SRC/hello.c" -lsonyc -lgcc
# c2. the same program compiled as Thumb-1 (libObj.so's code is Thumb): with
#     libhook.so preloaded, its fputs calls reach our ARM-mode interposer
$CC $(echo $CFLAGS | sed 's/-marm/-mthumb/') $EXEC -o "$OUT/hello-thumb" "$SRC/crt0.c" "$SRC/hello.c" -lsonyc -lgcc
