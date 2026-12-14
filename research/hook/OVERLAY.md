# The film overlay (`overlay.c`)

**What it draws:** a small strip of 35 mm film in the top-left corner, at (8, 8), away from Sony's battery indicator (top right, around x 440). It is 39 px tall, black at alpha 9/15, with a row of sprocket holes (white, alpha 5/15) along its top and bottom edges. Inside it: the film name (`st->film`) and the counter `12/36`, in white 1-bit DejaVu Sans Bold at 20 px (15 px capitals). The `/36` is grey, and the whole counter turns amber once `frame >= frames_per_roll`.
- The panel is as wide as its text: PORTRA 400 at 12/36 is 233 x 39 = 9.1k px; the widest possible is 363 px wide, 14.2k px. A name is cut at a space to fit 260 px, and is never wider than that.
- `frame < 0` hides the counter. `frames_per_roll <= 0` shows the frame number alone. Both are clamped to 999. With no name and no counter it draws nothing and returns 0. Lower case is shown as upper case, and characters with no glyph show as `?`.
- The frame number is padded to the per-roll count's digits, so the panel keeps the same width for the whole roll. A panel that shrank would leave stale pixels behind, because the renderer can't read the frame to restore them.

**Constraints, as `overlay.h` sets them:**
- Writes only, one row at a time, each pixel exactly once. Pixel pairs go out as aligned 32-bit stores, about half as many stores as pixels.
- No libc, malloc, floating point or division.
- The stack stays under about 170 bytes.
- Built for the camera (`-marm -march=armv6k -mtune=mpcore -mfloat-abi=soft -Os -ffreestanding`), the object is 3.5 KB of text (1.8 KB of it is the font), with no data, no bss, and `nm -u` empty. That holds at -Os, -O2 and -O3, with or without `-ffreestanding` or `-fno-tree-loop-distribute-patterns`: the code has no fill loops for GCC to turn into `memset`.
- The panel replaces Sony's pixels in its box rather than blending with them. Over an opaque Sony screen (menus, USB mode) the box is therefore a see-through window onto live view.

**Open:** formats 1 and 7 are both drawn as the RGBA4444 layout seen in the screen dump. If one of them turns out to be a different layout, the colours will be wrong but the geometry will still be right.

**Regenerate the font** (only if `gen_font.py` changes; `font.h` is committed):

    export MSYS_NO_PATHCONV=1
    docker run --rm -v "$(pwd -W):/repo" --entrypoint sh nex5n-darkroom:1 -c 'apt-get update >/dev/null && apt-get install -y --no-install-recommends fonts-dejavu-core >/dev/null && python3 -I /repo/research/hook/font/gen_font.py'

**Preview and write check:** `sh research/hook/preview/run.sh` (about 30 s, in Docker).
- It builds `preview/preview.c` natively with `-DNEX5N_OVERLAY_TRACE`, which routes every frame store through counters.
- It checks that `overlay.c` imports nothing at -Os, -O2 and -O3. It also checks the following, on canary-filled frames and with an odd base address and stride: each pixel is written at most once, nothing outside the panel changes, nothing is read, every 32-bit store is aligned, unknown formats and sizes are refused, and the panel stays under 30k px and left of x 400.
- It writes PNGs to `research/tools/build/overlay/` (git-ignored). `screen_*` files are drawn on the real screen dump and contain Sony's UI, so keep them out of git. `blank_*_zoom.png` shows the corner at 2x over magenta, grey, white and a photo.
