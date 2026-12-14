# The film overlay (`overlay.c`)

**What it draws:** a small strip of 35 mm film in the top-left corner, at (8, 8), away from Sony's battery indicator (top right, around x 440). It is 39 px tall, black at alpha 9/15, with a row of sprocket holes (white, alpha 5/15) along its top and bottom edges. Inside it: the film name (`st->film`) and the counter `12/36`, in white 1-bit DejaVu Sans Bold at 20 px (15 px capitals). The `/36` is grey, and the whole counter turns amber once `frame >= frames_per_roll`.
- The panel is as wide as its text: PORTRA 400 at 12/36 is 233 x 39 = 9.1k px; the widest possible is 363 px wide, 14.2k px. A name is cut at a space to fit 260 px, and is never wider than that.
- `frame < 0` hides the counter. `frames_per_roll <= 0` shows the frame number alone. Both are clamped to 999. With no name and no counter it draws nothing and returns 0. Lower case is shown as upper case, and characters with no glyph show as `?`.
- The frame number is padded to the per-roll count's digits, so the panel keeps the same width for the whole roll. A panel that shrank would leave stale pixels behind, because the renderer can't read the frame to restore them.

**The film shelf** (`state.shelf_n > 0`): a fixed panel below the strip, at (8, 51), 223 x 142 = 31.7k px, same black, in DejaVu Sans Bold 16 px (`font/font_s.h`, 12 px capitals). Top to bottom: `LOAD FILM` and the roll lengths `24 36` (the chosen one amber, the other grey), a rule, 5 film names around the selection (in the middle where it can be; at the ends of the list it moves to the top or bottom line), the selected one on an amber bar in black, a scroll bar at the right, a rule, then the selected film's `ISO 400` and kind (`COLOUR`, `SLIDE`, `X-PRO`, `B&W`, `CINE`).
- The names come from `films.h` (`gen_films.py`): the brand dropped unless the rest is only a speed (`CINESTILL 800T`), sorted by shelf and name. The generator checks each fits the shelf's 200 px name column and the strip's 260 px; a name that didn't would be cut at a glyph. Out-of-range selections, kinds and ISOs are clamped or left blank.
- `state.clear`: also write transparent pixels over the rest of the strip's widest box (8, 8)-(388, 46) and the shelf's box. The hook sets it for 4 frames after the shelf closes or the roll changes, as nothing else would erase the old pixels.

**Constraints, as `overlay.h` sets them:**
- Writes only, one row at a time, each pixel exactly once. Pixel pairs go out as aligned 32-bit stores, about half as many stores as pixels.
- No libc, malloc, floating point or division.
- The stack stays under about 320 bytes (216 in the draw function at -Os, `-fstack-usage`).
- Built for the camera (`-marm -march=armv6k -mtune=mpcore -mfloat-abi=soft -Os -ffreestanding`), the object is 6.8 KB of text (3 KB of it is the two fonts), with no data, no bss, and `nm -u` empty. That holds at -Os, -O2 and -O3, with or without `-ffreestanding` or `-fno-tree-loop-distribute-patterns`: the code has no fill loops for GCC to turn into `memset`.
- The panel replaces Sony's pixels in its box rather than blending with them. Over an opaque Sony screen (menus, USB mode) the box is therefore a see-through window onto live view.

**Open:** formats 1 and 7 are both drawn as the RGBA4444 layout seen in the screen dump. If one of them turns out to be a different layout, the colours will be wrong but the geometry will still be right.

**Regenerate the fonts** (only if `gen_font.py` changes; `font.h` and `font_s.h` are committed):

    export MSYS_NO_PATHCONV=1
    docker run --rm -v "$(pwd -W):/repo" --entrypoint sh nex5n-darkroom:1 -c 'apt-get update >/dev/null && apt-get install -y --no-install-recommends fonts-dejavu-core >/dev/null && cd /repo/research/hook/font && python3 -I gen_font.py && python3 -I gen_font.py --size 16 --prefix font_s --out font_s.h'

**Regenerate the film list** (`films.h`, committed; then check the names still fit):

    docker run --rm -v "$(pwd -W):/repo" -w /repo --entrypoint python3 nex5n-darkroom:1 -I research/hook/gen_films.py

**Preview and write check:** `sh research/hook/preview/run.sh` (about 30 s, in Docker).
- It builds `preview/preview.c` natively with `-DNEX5N_OVERLAY_TRACE`, which routes every frame store through counters.
- It checks that `overlay.c` imports nothing at -Os, -O2 and -O3. It also checks the following, on canary-filled frames and with an odd base address and stride: each pixel is written at most once, nothing outside the panel changes, nothing is read, every 32-bit store is aligned, unknown formats and sizes are refused, the strip stays under 30k px and left of x 400, the shelf fills its fixed box at (8, 51) under 250 x 200, and a clearing frame covers every pixel the widest strip and the open shelf write. The shelf is checked with the real table and with odd ones (names too long, missing glyphs, kinds and selections out of range).
- It writes PNGs to `research/tools/build/overlay/` (git-ignored). `screen_*` files are drawn on the real screen dump and contain Sony's UI, so keep them out of git. `blank_*_zoom.png` shows the corner at 2x over magenta, grey, white and a photo. The shelf: `08_shelf_top_36`, `09_shelf_portra400_36`, `10_shelf_mid_24`, `11_shelf_mid_36`, `12_shelf_end_24`, and `13_closed_clear` (the clearing frame).
