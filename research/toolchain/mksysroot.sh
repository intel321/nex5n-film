#!/bin/sh
# Build the camera sysroot in research/tools/sysroot (git-ignored: Sony files).
# Run from the repo root in Git Bash:  sh research/toolchain/mksysroot.sh
# Re-extracts the root fs (axfs) and /usr (ext2) from the NAND dump with real
# symlinks, then adds the fix-up links listed in sysroot/SYSROOT-FIXES.txt.
set -e
export MSYS_NO_PATHCONV=1
REPO=$(cd "$(dirname "$0")/../.." && pwd -W 2>/dev/null || pwd)
DUMP=${DUMP:-research/camera/2026-12-13/nflasha_unpacked}
rm -rf research/tools/sysroot
mkdir -p research/tools/sysroot
docker run --rm \
  -v "$REPO/research/toolchain:/tc:ro" \
  -v "$REPO/research/tools/fwtool.py:/fwtool:ro" \
  -v "$REPO/$DUMP:/dump:ro" \
  -v "$REPO/research/tools/sysroot:/sysroot" \
  nex5n-arm:1 python3 /tc/mksysroot.py /fwtool /dump /sysroot
