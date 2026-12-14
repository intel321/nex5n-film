/* nex5n film overlay renderer: a small film-strip panel in the top-left corner of the OSD frame,
 * with the film's name and the frame counter. See overlay.h for the interface, OVERLAY.md for
 * the look and how to preview it.
 *
 * Rules (overlay.h): the frame is uncached, so this only writes, each pixel once, row by row, in
 * the panel's box and nowhere else; pairs of pixels go out as one aligned 32-bit store. No libc,
 * no malloc, no floating point, no division (the ARMv6 has no divide instruction; libgcc's would
 * be an import). Builds freestanding for the camera and natively for the host previews.
 *
 * Host builds can define NEX5N_OVERLAY_TRACE to route every frame store through
 * nex5n_overlay_trace16/32 (defined by the preview), which count writes per pixel.
 */
#include <stdint.h>

#include "overlay.h"
#include "font/font.h"

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "the 32-bit pixel-pair stores assume a little-endian CPU"
#endif

#ifdef NEX5N_OVERLAY_TRACE
void nex5n_overlay_trace16(uint16_t *p, uint16_t v);
void nex5n_overlay_trace32(uint16_t *p, uint32_t v);
#define WR16(p, v) nex5n_overlay_trace16((p), (v))
#define WR32(p, v) nex5n_overlay_trace32((p), (v))
#else
typedef uint32_t __attribute__((may_alias)) u32a;
#define WR16(p, v) (*(volatile uint16_t *)(p) = (v))
#define WR32(p, v) (*(volatile u32a *)(void *)(p) = (v))
#endif

/* Geometry, in screen pixels. */
#define FRAME_W     640
#define FRAME_H     480
#define PANEL_X     8           /* top-left corner of the panel */
#define PANEL_Y     8
#define PAD_L       8           /* text cells carry ~2 px side bearing of their own */
#define PAD_R       8
#define GAP         14          /* between the name and the counter */
#define BAND        8           /* sprocket band, top and bottom */
#define HOLE_Y      2           /* first hole row inside a band */
#define HOLE_W      6
#define HOLE_H      4
#define HOLE_PITCH  11
#define HOLE_MARGIN 3           /* least band before the first and after the last hole */
#define TEXT_PAD    4           /* rows between the top band and the text cells */
#define TEXT_Y      (BAND + TEXT_PAD)
#define PANEL_H     (TEXT_Y + FONT_H + BAND)   /* the cells' 4 descender rows pad the bottom */
#define NAME_MAX_W  260         /* the name is cut to this many pixels and glyphs, so the */
#define NAME_MAX_N  24          /* panel ends left of x 400 (Sony's battery is at ~440) */
#define CNT_MAX_N   7           /* "999/999" */

/* Colours, RGBA4444. */
#define C_PANEL     NEX5N_RGBA4444(0, 0, 0, 9)
#define C_HOLE      NEX5N_RGBA4444(15, 15, 15, 5)
#define C_TEXT      NEX5N_RGBA4444(15, 15, 15, 15)
#define C_DIM       NEX5N_RGBA4444(11, 11, 11, 15)  /* "/36" */
#define C_FULL      NEX5N_RGBA4444(15, 10, 0, 15)   /* counter once the roll is shot */

/* A pen writes one row left to right. A pixel at a word-aligned address waits for its right
 * neighbour so the two go out as one 32-bit store; anything left over goes out as 16 bits. */
struct pen {
    uint16_t *d;                /* next pixel */
    uint32_t pend;              /* pixel waiting at d - 1, if has */
    int has;
};

static void put(struct pen *p, uint32_t v)
{
    uint16_t *d = p->d++;
    if (!((uintptr_t)d & 2)) {
        p->pend = v;
        p->has = 1;
    } else if (p->has) {
        WR32(d - 1, p->pend | v << 16);
        p->has = 0;
    } else {
        WR16(d, (uint16_t)v);
    }
}

static void flush(struct pen *p)
{
    if (p->has)
        WR16(p->d - 1, (uint16_t)p->pend);
    p->has = 0;
}

static void run(struct pen *p, uint32_t v, int n)
{
    while (n-- > 0)
        put(p, v);
}

/* One row of glyph g (an index into the font tables). */
static void glyph_row(struct pen *p, int g, int row, uint32_t fg, uint32_t bg)
{
    int w = font_w[g];
    unsigned bit = font_off[g] + (unsigned)(row * w);
    while (w-- > 0) {
        put(p, (font_bits[bit >> 3] << (bit & 7)) & 0x80 ? fg : bg);
        bit++;
    }
}

static int glyph(unsigned ch)
{
    if (ch >= 'a' && ch <= 'z')
        ch -= 'a' - 'A';
    if (ch < FONT_FIRST || ch > FONT_LAST || !font_w[ch - FONT_FIRST])
        ch = '?';
    return (int)ch - FONT_FIRST;
}

/* Decimal digits of 0 <= n <= 999, most significant first, without division; returns the count. */
static int digits(int n, uint8_t *out)
{
    int h = 0, t = 0, k = 0;
    while (n >= 100) { n -= 100; h++; }
    while (n >= 10) { n -= 10; t++; }
    if (h) out[k++] = (uint8_t)h;
    if (h || t) out[k++] = (uint8_t)t;
    out[k++] = (uint8_t)n;
    return k;
}

/* One sprocket row: n holes spanning span pixels from margin; round = a hole's top or bottom row. */
static void holes_row(struct pen *p, int pw, int margin, int span, int n, int round)
{
    int i;
    run(p, C_PANEL, margin);
    for (i = 0; i < n; i++) {
        if (i)
            run(p, C_PANEL, HOLE_PITCH - HOLE_W);
        put(p, round ? C_PANEL : C_HOLE);
        run(p, C_HOLE, HOLE_W - 2);
        put(p, round ? C_PANEL : C_HOLE);
    }
    run(p, C_PANEL, pw - margin - span);
}

int nex5n_overlay_draw(uint16_t *bits, int row_pixels, int width, int height, int fmt,
                       const struct nex5n_overlay_state *st)
{
    uint8_t name[NAME_MAX_N], cnt[CNT_MAX_N], dg[3];
    int nn = 0, nc = 0, name_w = 0, cnt_w = 0, cnt_dim = CNT_MAX_N, full = 0, blank_w = 0;
    int pw, holes, span, margin, r, i;

    if (!bits || !st || (fmt != 1 && fmt != 7) || width != FRAME_W || height != FRAME_H
        || row_pixels < width)
        return -1;

    /* The name: what fits in NAME_MAX_W pixels, cut at a space if it can be; spaces trimmed. */
    if (st->film) {
        const char *s = st->film;
        int sp_n = 0, sp_w = 0;
        while (*s == ' ')
            s++;
        while (*s) {
            int g = glyph((unsigned char)*s);
            if (nn == NAME_MAX_N || name_w + font_w[g] > NAME_MAX_W) {
                if (sp_n) {
                    nn = sp_n;
                    name_w = sp_w;
                }
                break;
            }
            if (g == ' ' - FONT_FIRST) {
                sp_n = nn;
                sp_w = name_w;
            }
            name[nn++] = (uint8_t)g;
            name_w += font_w[g];
            s++;
        }
        while (nn && name[nn - 1] == ' ' - FONT_FIRST)
            name_w -= font_w[name[--nn]];
    }

    /* The counter: "frame/per-roll", the frame padded to the per-roll's digits so the panel keeps
     * its width all through a roll (a narrower panel would leave stale pixels we can't erase). */
    if (st->frame >= 0) {
        uint8_t rd[3];
        int f = st->frame > 999 ? 999 : st->frame;
        int roll = st->frames_per_roll > 999 ? 999 : st->frames_per_roll;
        int nf = digits(f, dg), nr = roll > 0 ? digits(roll, rd) : 0;
        if (nr > nf)                                    /* blank digit cells, not a fill loop: */
            blank_w = (nr - nf) * FONT_DIGIT_W;         /* GCC may turn one into memset */
        for (i = 0; i < nf; i++)
            cnt[nc++] = (uint8_t)('0' - FONT_FIRST + dg[i]);
        if (nr) {                           /* (no per-roll count, roll <= 0: the frame alone) */
            cnt_dim = nc;
            cnt[nc++] = '/' - FONT_FIRST;
            for (i = 0; i < nr; i++)
                cnt[nc++] = (uint8_t)('0' - FONT_FIRST + rd[i]);
            full = f >= roll;
        }
        cnt_w = blank_w + (nc - (nr ? 1 : 0)) * FONT_DIGIT_W
                + (nr ? font_w['/' - FONT_FIRST] : 0);
    }
    if (!nn && !nc)
        return 0;                                       /* nothing to show: write nothing */

    pw = PAD_L + name_w + (nn && nc ? GAP : 0) + cnt_w + PAD_R;
    for (holes = span = 0; span + (holes ? HOLE_PITCH : HOLE_W) <= pw - 2 * HOLE_MARGIN; holes++)
        span += holes ? HOLE_PITCH : HOLE_W;
    margin = (pw - span) >> 1;

    for (r = 0; r < PANEL_H; r++) {
        struct pen p;
        int tr = r - TEXT_Y, hr = r < BAND ? r - HOLE_Y : r - (PANEL_H - BAND) - HOLE_Y;
        p.d = bits + (PANEL_Y + r) * row_pixels + PANEL_X;
        p.has = 0;
        p.pend = 0;
        if (r == 0 || r == PANEL_H - 1) {               /* cut corners */
            p.d++;
            run(&p, C_PANEL, pw - 2);
        } else if ((r < BAND || r >= PANEL_H - BAND) && hr >= 0 && hr < HOLE_H) {
            holes_row(&p, pw, margin, span, holes, hr == 0 || hr == HOLE_H - 1);
        } else if (tr >= 0 && tr < FONT_H) {
            run(&p, C_PANEL, PAD_L);
            for (i = 0; i < nn; i++)
                glyph_row(&p, name[i], tr, C_TEXT, C_PANEL);
            if (nn && nc)
                run(&p, C_PANEL, GAP);
            run(&p, C_PANEL, blank_w);
            for (i = 0; i < nc; i++)
                glyph_row(&p, cnt[i], tr, full ? C_FULL : i >= cnt_dim ? C_DIM : C_TEXT, C_PANEL);
            run(&p, C_PANEL, PAD_R);
        } else {
            run(&p, C_PANEL, pw);
        }
        flush(&p);
    }
    return 0;
}
