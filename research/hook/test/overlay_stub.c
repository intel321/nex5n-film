/* overlay_stub.c: stand-in for overlay.c (overlay.h API) until the real renderer exists.
 * Fills one small opaque amber rectangle, 12 px per character of the film name wide, so the
 * NEX5N_FILM override is visible in the pixel count. Write-only, no libc, like the real one. */
#include "overlay.h"

int nex5n_overlay_draw(uint16_t *bits, int row_pixels, int width, int height, int fmt,
                       const struct nex5n_overlay_state *st)
{
    const char *s = st && st->film ? st->film : "";
    int len = 0, x, y;
    uint16_t c = NEX5N_RGBA4444(15, 11, 0, 15);
    if ((fmt != 1 && fmt != 7) || width != 640 || height != 480 || row_pixels < width)
        return -1;
    while (s[len] && len < 40)
        len++;
    for (y = 424; y < 448; y++)
        for (x = 24; x < 24 + 12 * len; x++)
            bits[y * row_pixels + x] = c;
    return 0;
}
