#!/bin/sh
# qrun: run a camera ARM program under qemu, chrooted into a copy of the
# sysroot, so absolute paths (/lib/libsonyld.so, /etc/ld.so.cache, LD_PRELOAD
# paths) mean what they mean on the camera.  Runs INSIDE nex5n-arm:1.
#
#   qrun [qemu-arm options] /path/in/camera/fs [args...]
#   e.g. qrun -E LD_PRELOAD=/tmp/t/libhello.so /bin/busybox echo hi
#
# Why a chroot and not `qemu-arm -L /sysroot`: with -L, a path missing from
# the sysroot silently falls back to the container's own file.  Sony's loader
# opens /etc/ld.so.cache; the camera has none, so qemu hands it Debian's glibc
# cache, the loader rejects it ("Magic dint match ... ld.so.cache") and skips
# its default dirs: every libsony*.so is then "not found".
#
# Setup (first call): copies $SYSROOT (default /sysroot, mounted read-only)
# to $ROOT (default /r) and drops qemu-arm-static in as /qemu-arm.  Anything
# in $OUT (default /out, the build outputs) is copied to /tmp/t in the chroot.
# Needs root in the container (default) for chroot; no --privileged.
set -e
SYSROOT=${SYSROOT:-/sysroot}
ROOT=${ROOT:-/r}
OUT=${OUT:-/out}
if [ ! -x "$ROOT/qemu-arm" ]; then
  mkdir -p "$ROOT"
  cp -a "$SYSROOT/." "$ROOT/"
  cp /usr/bin/qemu-arm-static "$ROOT/qemu-arm"
  mkdir -p "$ROOT/tmp"
fi
if [ -d "$OUT" ]; then
  mkdir -p "$ROOT/tmp/t"
  cp -a "$OUT/." "$ROOT/tmp/t/"
fi
# -r 2.6.29: report the camera's kernel version to the guest (uname).
# -cpu arm11mpcore: emulate the camera's ARMv6K core, so an instruction it
# lacks (ARMv7 movw/movt, Thumb-2...) dies with SIGILL here as it would on the
# camera. qemu's default CPU accepts them silently. Override with QCPU=...
exec chroot "$ROOT" /qemu-arm -r 2.6.29 -cpu "${QCPU:-arm11mpcore}" "$@"
