#!/bin/sh
# Build the im.elf hook library for the NEX-5N (research/hook/README.md).
#
#   sh research/hook/build.sh        Git Bash, repo root: runs itself inside nex5n-arm:1
#
# Output: research/tools/build/hook/libnex5nhook.so (git-ignored). Links overlay.c, or
# test/overlay_stub.c while overlay.c doesn't exist (a warning says so). OVERLAY=path overrides.
# Flags: research/toolchain/README.md (ARM state, ARMv6K, soft float, Sony's libs only, two
# PT_LOADs, -z defs). -fvisibility=hidden: only GRM_bitmapGetPhysicalAddress is exported.
# -fno-tree-loop-distribute-patterns: no loops turned into memset/memcpy calls (no libc in the
# frame path).
set -e
if ! command -v arm-linux-gnueabi-gcc >/dev/null 2>&1; then
  export MSYS_NO_PATHCONV=1
  REPO=$(cd "$(dirname "$0")/../.." && (pwd -W 2>/dev/null || pwd))
  mkdir -p "$(dirname "$0")/../tools/build/hook"
  exec docker run --rm \
    -v "$REPO/research/hook:/hook:ro" \
    -v "$REPO/research/toolchain:/tc:ro" \
    -v "$REPO/research/tools/sysroot:/sysroot:ro" \
    -v "$REPO/research/tools/build/hook:/out" \
    nex5n-arm:1 sh /hook/build.sh "$@"
fi

HOOK=${HOOK:-/hook}
TC=${TC:-/tc}
SYSROOT=${SYSROOT:-/sysroot}
OUT=${OUT:-/out}
CC=arm-linux-gnueabi-gcc
mkdir -p "$OUT"

CFLAGS="-marm -march=armv6k -mtune=mpcore -mfloat-abi=soft -Os -Wall \
  -fno-stack-protector -U_FORTIFY_SOURCE -fno-unwind-tables -fno-asynchronous-unwind-tables \
  -fno-tree-loop-distribute-patterns -fvisibility=hidden -I$HOOK -I$HOOK/font -I$TC/tests"
LDFLAGS="-nostdlib -fPIC -shared -Wl,-z,defs -Wl,--hash-style=both -Wl,-z,noseparate-code \
  -L$SYSROOT/lib -L$SYSROOT/usr/lib -Wl,-rpath-link=$SYSROOT/lib:$SYSROOT/usr/lib"

if [ -z "$OVERLAY" ]; then
  OVERLAY=$HOOK/overlay.c
  if [ ! -f "$OVERLAY" ]; then
    OVERLAY=$HOOK/test/overlay_stub.c
    echo "build.sh: WARNING: no overlay.c yet, linking test/overlay_stub.c" >&2
  fi
fi

$CC $CFLAGS $LDFLAGS -Wl,-soname,libnex5nhook.so -o "$OUT/libnex5nhook.so" \
  "$HOOK/nex5n_hook.c" "$OVERLAY" -lsonydl -lsonyc -lgcc
arm-linux-gnueabi-strip --strip-unneeded -o "$OUT/libnex5nhook.stripped.so" "$OUT/libnex5nhook.so"
echo "build.sh: $OUT/libnex5nhook.so ($(wc -c < "$OUT/libnex5nhook.so") bytes, stripped \
$(wc -c < "$OUT/libnex5nhook.stripped.so")), overlay: ${OVERLAY#$HOOK/}"
