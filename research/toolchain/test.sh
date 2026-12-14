#!/bin/sh
# Build the tests and run every offline proof. From the repo root, Git Bash:
#   sh research/toolchain/test.sh            (needs nex5n-arm:1 and the sysroot)
# Outputs go to research/tools/build (git-ignored).
set -e
export MSYS_NO_PATHCONV=1
REPO=$(cd "$(dirname "$0")/../.." && pwd -W 2>/dev/null || pwd)
mkdir -p research/tools/build
docker run --rm \
  -v "$REPO/research/toolchain:/tc:ro" \
  -v "$REPO/research/tools/sysroot:/sysroot:ro" \
  -v "$REPO/research/tools/build:/out" \
  nex5n-arm:1 sh -c 'sh /tc/tests/build.sh && sh /tc/tests/run.sh'
