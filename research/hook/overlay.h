/* nex5n film overlay: the interface between the im.elf hook (nex5n_hook.c) and the renderer
 * (overlay.c). Both build for the camera (ARMv6K, soft float, Sony's NetBSD-style libc) and the
 * renderer also builds for the host, for previews.
 *
 * The frame: 640 x 480, 16-bit little-endian words, RGBA4444 as seen in the live screen dump
 * (2026-12-13): red in bits 15-12, green 11-8, blue 7-4, alpha 3-0 (0 = transparent, 15 = opaque).
 * GRM calls the 16-bit OSD formats 1 and 7; which one is this layout is still open, so the format
 * code is passed through and the renderer may refuse formats it doesn't know (return -1).
 *
 * The frame memory is uncached and mapped from /dev/mem: the renderer must only WRITE, each pixel
 * at most once per call, never read it back, and touch as small an area as it can. No malloc, no
 * libc calls, no floating point, no blocking: it runs on GRM's worker thread inside im.elf.
 */
#ifndef NEX5N_OVERLAY_H
#define NEX5N_OVERLAY_H

#include <stdint.h>

#define NEX5N_RGBA4444(r, g, b, a) \
    ((uint16_t)((((r) & 15) << 12) | (((g) & 15) << 8) | (((b) & 15) << 4) | ((a) & 15)))

struct nex5n_overlay_state {
    const char *film;       /* e.g. "PORTRA 400"; upper-case ASCII, may be 0 */
    int frame;              /* frames shot on this roll; < 0 hides the counter */
    int frames_per_roll;    /* e.g. 36 */
};

/* Draws the overlay into the frame. bits: first pixel of the frame; row_pixels: pixels per row
 * (stride in pixels, >= width); fmt: GRM pixel format code. Returns 0 if drawn, -1 if the format
 * or size is not one it handles (then it wrote nothing). */
int nex5n_overlay_draw(uint16_t *bits, int row_pixels, int width, int height, int fmt,
                       const struct nex5n_overlay_state *st);

#endif
