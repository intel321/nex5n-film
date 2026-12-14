#!/bin/sh
# Build the once-per-shot probe library for im.elf (research/hook/probe/README.md).
#
#   sh research/hook/probe/build.sh        Git Bash, repo root: runs itself inside nex5n-arm:1
#
# Output: research/tools/build/probe/libnex5nprobe.so (git-ignored). Same flags as
# research/hook/build.sh (ARM state, ARMv6K, soft float, Sony's libs only, two PT_LOADs, -z defs).
# -fvisibility=hidden: only the eight wrapped libmpr symbols are exported.
set -e
if ! command -v arm-linux-gnueabi-gcc >/dev/null 2>&1; then
  export MSYS_NO_PATHCONV=1
  REPO=$(cd "$(dirname "$0")/../../.." && (pwd -W 2>/dev/null || pwd))
  mkdir -p "$(dirname "$0")/../../tools/build/probe"
  exec docker run --rm \
    -v "$REPO/research/hook/probe:/probe:ro" \
    -v "$REPO/research/toolchain:/tc:ro" \
    -v "$REPO/research/tools/sysroot:/sysroot:ro" \
    -v "$REPO/research/tools/build/probe:/out" \
    nex5n-arm:1 sh /probe/build.sh "$@"
fi

PROBE=${PROBE:-/probe}
TC=${TC:-/tc}
SYSROOT=${SYSROOT:-/sysroot}
OUT=${OUT:-/out}
CC=arm-linux-gnueabi-gcc
mkdir -p "$OUT"

CFLAGS="-marm -march=armv6k -mtune=mpcore -mfloat-abi=soft -Os -Wall \
  -fno-stack-protector -U_FORTIFY_SOURCE -fno-unwind-tables -fno-asynchronous-unwind-tables \
  -fno-tree-loop-distribute-patterns -fvisibility=hidden -I$TC/tests"
LDFLAGS="-nostdlib -fPIC -shared -Wl,-z,defs -Wl,--hash-style=both -Wl,-z,noseparate-code \
  -L$SYSROOT/lib -L$SYSROOT/usr/lib -Wl,-rpath-link=$SYSROOT/lib:$SYSROOT/usr/lib"

$CC $CFLAGS $LDFLAGS -Wl,-soname,libnex5nprobe.so -o "$OUT/libnex5nprobe.so" \
  "$PROBE/nex5n_probe.c" -lsonydl -lsonyc -lgcc
arm-linux-gnueabi-strip --strip-unneeded -o "$OUT/libnex5nprobe.stripped.so" "$OUT/libnex5nprobe.so"
echo "build.sh: $OUT/libnex5nprobe.so ($(wc -c < "$OUT/libnex5nprobe.so") bytes, stripped \
$(wc -c < "$OUT/libnex5nprobe.stripped.so"))"
