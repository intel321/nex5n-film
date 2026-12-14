#!/bin/sh
# Build the overlay preview natively, run its write check, and render PNGs. Offline, in Docker.
#
#   sh research/hook/preview/run.sh            (Git Bash or any sh, from the repo root)
#
# Output (git-ignored): research/tools/build/overlay/
#   screen_*  the overlay on the real screen dump (Sony's UI: keep out of git), when it exists
#   blank_*   the overlay on a transparent frame, over magenta, grey, white and a photo
# The photo is the sample ARW in samples/ if present, else a synthetic sky.
# Exit status: the write check's (0 = all passed).
set -e
if [ "$1" != "--inner" ]; then
    root=$(cd "$(dirname "$0")/../../.." && (pwd -W 2>/dev/null || pwd))
    export MSYS_NO_PATHCONV=1
    exec docker run --rm -v "$root:/repo" -w /repo --entrypoint sh nex5n-darkroom:1 \
        /repo/research/hook/preview/run.sh --inner
fi

# Inside the container (Debian bookworm with python3, numpy, Pillow, rawpy).
if ! command -v gcc >/dev/null; then
    apt-get update >/dev/null && DEBIAN_FRONTEND=noninteractive \
        apt-get install -y --no-install-recommends gcc libc6-dev >/dev/null
fi
out=research/tools/build/overlay
screen=research/camera/2026-12-13/screen/plane_859bf000.bin
photo=samples/DCIM/100MSDCF/DSC02519.ARW
mkdir -p "$out/raw/blank" "$out/raw/screen" /tmp/ov

# The renderer must build clean, and import nothing even without -ffreestanding (GCC can turn
# a fill loop into a memset call).
gcc -c -Os -Wall -Wextra -Werror -ffreestanding -o /tmp/ov/overlay.o research/hook/overlay.c
for o in -Os -O2 -O3; do
    gcc -c $o -Wall -Wextra -Werror -o /tmp/ov/imports.o research/hook/overlay.c
    if [ -n "$(nm -u /tmp/ov/imports.o)" ]; then
        echo "overlay.c at $o imports: $(nm -u /tmp/ov/imports.o | tr '\n' ' ')"
        exit 1
    fi
done
gcc -O2 -Wall -Wextra -DNEX5N_OVERLAY_TRACE -o /tmp/ov/preview \
    research/hook/preview/preview.c research/hook/overlay.c

status=0
/tmp/ov/preview - "$out/raw/blank" || status=$?
if [ -f "$screen" ]; then
    /tmp/ov/preview "$screen" "$out/raw/screen" >/dev/null || status=$?
fi
set -- "$out/raw/blank" "$out" --prefix blank_
[ -f "$photo" ] && set -- "$@" --photo "$photo"
python3 -I research/hook/preview/to_png.py "$@" >/dev/null
if [ -f "$screen" ]; then
    set -- "$out/raw/screen" "$out" --prefix screen_
    [ -f "$photo" ] && set -- "$@" --photo "$photo"
    python3 -I research/hook/preview/to_png.py "$@" >/dev/null
fi
echo "PNGs in $out/"
exit $status
