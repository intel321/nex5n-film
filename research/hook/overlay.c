/* nex5n film overlay renderer: a small film-strip panel in the top-left corner of the OSD frame,
 * with the film's name and the frame counter, and below it, while it's open, the film shelf (a
 * list of films to load a roll from). See overlay.h for the interface, OVERLAY.md for the look
 * and how to preview it.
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
#include "font/font_s.h"

#if FONT_S_FIRST != FONT_FIRST || FONT_S_LAST != FONT_LAST
#error "the two fonts must share their index (gen_font.py's CHARS)"
#endif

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

/* the widest strip: a name cut to NAME_MAX_W, the gap, "999/999" */
#define STRIP_MAX_W (PAD_L + NAME_MAX_W + GAP + 6 * FONT_DIGIT_W + font_w['/' - FONT_FIRST] + PAD_R)

/* The film shelf: a fixed-size panel below the strip, in the small font (font_s.h).
 *   edge | header: LOAD FILM ... 24 36 | rule | SH_VIS lines of names | rule | footer: ISO, kind | edge
 * plus a scroll bar right of the names. */
#define SH_GAP      4           /* rows between the strip and the shelf */
#define SH_X        PANEL_X
#define SH_Y        (PANEL_Y + PANEL_H + SH_GAP)
#define SH_PAD_L    8
#define SH_NAME_W   200         /* the name column: gen_films.py checks that every name fits */
#define SH_SEL_L    3           /* the selection bar runs from x 3 ... */
#define SH_SEL_EXT  3           /* ... to 3 px past the name column */
#define SH_BAR_GAP  6           /* name column to scroll bar */
#define SH_BAR_W    3
#define SH_PAD_R    6
#define SH_W        (SH_PAD_L + SH_NAME_W + SH_BAR_GAP + SH_BAR_W + SH_PAD_R)
#define SH_VIS      5           /* films shown; the selection in the middle where it can be */
#define SH_LINE     18          /* a line: SH_TXT_Y rows, then the 15-row cell (caps in its top 12) */
#define SH_TXT_Y    3
#define SH_EDGE     3           /* rows above the header and below the footer */
#define SH_RULE     5           /* between the parts, a 1-px rule in its middle row */
#define SH_LIST_Y   (SH_EDGE + SH_LINE + SH_RULE)
#define SH_LIST_H   (SH_VIS * SH_LINE)
#define SH_FOOT_Y   (SH_LIST_Y + SH_LIST_H + SH_RULE)
#define SH_H        (SH_FOOT_Y + SH_LINE + SH_EDGE)
#define SH_ROLL_GAP 10          /* between "24" and "36" */
#define SH_THUMB_MIN 6          /* least scroll-thumb rows */

/* Colours, RGBA4444. */
#define C_PANEL     NEX5N_RGBA4444(0, 0, 0, 9)
#define C_HOLE      NEX5N_RGBA4444(15, 15, 15, 5)
#define C_TEXT      NEX5N_RGBA4444(15, 15, 15, 15)
#define C_DIM       NEX5N_RGBA4444(11, 11, 11, 15)  /* "/36" */
#define C_FULL      NEX5N_RGBA4444(15, 10, 0, 15)   /* counter once the roll is shot */
#define C_CLEAR     NEX5N_RGBA4444(0, 0, 0, 0)      /* transparent: erases what we drew before */
#define C_SEL       NEX5N_RGBA4444(15, 10, 0, 15)   /* the shelf's selection bar */
#define C_SEL_TEXT  NEX5N_RGBA4444(0, 0, 0, 15)
#define C_FAINT     NEX5N_RGBA4444(7, 7, 7, 15)     /* the roll length not chosen */
#define C_RULE      NEX5N_RGBA4444(15, 15, 15, 4)
#define C_TRACK     NEX5N_RGBA4444(15, 15, 15, 3)   /* scroll bar */
#define C_THUMB     NEX5N_RGBA4444(15, 15, 15, 12)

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

/* Skip a pixel, writing nothing there. */
static void skip(struct pen *p)
{
    flush(p);
    p->d++;
}

/* One row of glyph g (an index into the font tables fw, fo, fb). */
static void glyph_row_f(struct pen *p, const uint8_t *fw, const uint16_t *fo, const uint8_t *fb,
                        int g, int row, uint32_t fg, uint32_t bg)
{
    int w = fw[g];
    unsigned bit = fo[g] + (unsigned)(row * w);
    while (w-- > 0) {
        put(p, (fb[bit >> 3] << (bit & 7)) & 0x80 ? fg : bg);
        bit++;
    }
}

static void glyph_row(struct pen *p, int g, int row, uint32_t fg, uint32_t bg)
{
    glyph_row_f(p, font_w, font_off, font_bits, g, row, fg, bg);
}

/* The glyph index of ch in a font with widths fw: lower case as upper, missing glyphs as '?'. */
static int glyph_in(const uint8_t *fw, unsigned ch)
{
    if (ch >= 'a' && ch <= 'z')
        ch -= 'a' - 'A';
    if (ch < FONT_FIRST || ch > FONT_LAST || !fw[ch - FONT_FIRST])
        ch = '?';
    return (int)ch - FONT_FIRST;
}

static int glyph(unsigned ch)
{
    return glyph_in(font_w, ch);
}

/* Decimal digits of 0 <= n <= 9999, most significant first, without division; returns the count. */
static int digits(int n, uint8_t *out)
{
    int th = 0, h = 0, t = 0, k = 0;
    while (n >= 1000) { n -= 1000; th++; }
    while (n >= 100) { n -= 100; h++; }
    while (n >= 10) { n -= 10; t++; }
    if (th) out[k++] = (uint8_t)th;
    if (th || h) out[k++] = (uint8_t)h;
    if (th || h || t) out[k++] = (uint8_t)t;
    out[k++] = (uint8_t)n;
    return k;
}

/* a / b for b > 0, by shift and subtract (the ARMv6 has no divide; libgcc's would be an import). */
static unsigned udiv(unsigned a, unsigned b)
{
    unsigned q = 0, bit = 1;
    while (b < a && !(b & 0x80000000u)) {
        b <<= 1;
        bit <<= 1;
    }
    while (bit) {
        if (a >= b) {
            a -= b;
            q |= bit;
        }
        b >>= 1;
        bit >>= 1;
    }
    return q;
}

/* ---- the shelf's text, in the small font ---- */

static int text_w_s(const char *s)
{
    int w = 0;
    while (*s)
        w += font_s_w[glyph_in(font_s_w, (unsigned char)*s++)];
    return w;
}

/* Pixel row tr of string s, cut after the last glyph that fits in w pixels, then bg to w. */
static void text_row_s(struct pen *p, const char *s, int tr, int w, uint32_t fg, uint32_t bg)
{
    for (; *s; s++) {
        int g = glyph_in(font_s_w, (unsigned char)*s);
        if (font_s_w[g] > w)
            break;
        glyph_row_f(p, font_s_w, font_s_off, font_s_bits, g, tr, fg, bg);
        w -= font_s_w[g];
    }
    run(p, bg, w);
}

static const char kind_names[NEX5N_KINDS][7] = { "COLOUR", "SLIDE", "X-PRO", "B&W", "CINE" };

struct shelf {
    const struct nex5n_overlay_state *st;
    int n, sel, first;          /* films, the selected one, the first shown */
    int thumb_y, thumb_h;       /* the scroll bar's thumb, rows into the list */
    int label_w, kind_w, roll_w;    /* widths: "ISO ", the kind, "24  36" */
    char iso[5];                /* the selected film's box ISO, in digits */
    const char *kind;
};

static void shelf_layout(struct shelf *sh, const struct nex5n_overlay_state *st)
{
    uint8_t dg[4];
    const struct nex5n_film *f;
    int vis, k, i;
    sh->st = st;
    sh->n = st->shelf_n;
    sh->sel = st->shelf_sel < 0 ? 0 : st->shelf_sel >= sh->n ? sh->n - 1 : st->shelf_sel;
    vis = sh->n < SH_VIS ? sh->n : SH_VIS;
    sh->first = sh->sel - SH_VIS / 2;
    if (sh->first > sh->n - vis)
        sh->first = sh->n - vis;
    if (sh->first < 0)
        sh->first = 0;
    sh->thumb_h = (int)udiv((unsigned)(SH_LIST_H * vis), (unsigned)sh->n);
    if (sh->thumb_h < SH_THUMB_MIN)
        sh->thumb_h = SH_THUMB_MIN;
    sh->thumb_y = sh->n > vis ? (int)udiv((unsigned)((SH_LIST_H - sh->thumb_h) * sh->first),
                                          (unsigned)(sh->n - vis)) : 0;
    f = &st->shelf[sh->sel];
    k = digits(f->iso > 9999 ? 9999 : f->iso, dg);
    for (i = 0; i < k; i++)
        sh->iso[i] = (char)('0' + dg[i]);
    sh->iso[k] = 0;
    sh->kind = f->kind < NEX5N_KINDS ? kind_names[f->kind] : "";
    sh->label_w = text_w_s("ISO ");
    sh->kind_w = text_w_s(sh->kind);
    sh->roll_w = 4 * FONT_S_DIGIT_W + SH_ROLL_GAP;
}

/* What every line but the list's has right of the name column: the scroll bar's place, empty. */
#define SH_RIGHT    (SH_W - SH_PAD_L - SH_NAME_W)

/* One pixel row r (0 .. SH_H - 1) of the open shelf, SH_W pixels. */
static void shelf_row(struct pen *p, const struct shelf *sh, int r, int clear)
{
    const struct nex5n_overlay_state *st = sh->st;
    int tr, i;

    if (r == 0 || r == SH_H - 1) {                      /* cut corners */
        if (clear) put(p, C_CLEAR); else skip(p);
        run(p, C_PANEL, SH_W - 2);
        if (clear) put(p, C_CLEAR);
        return;
    }
    if (r >= SH_LIST_Y && r < SH_LIST_Y + SH_LIST_H) {  /* a film */
        int t = r - SH_LIST_Y, idx;
        uint32_t bg = C_PANEL, fg = C_TEXT;
        for (i = 0; t >= SH_LINE; i++)
            t -= SH_LINE;
        idx = sh->first + i;
        tr = t - SH_TXT_Y;
        if (idx == sh->sel) {
            bg = C_SEL;
            fg = C_SEL_TEXT;
        }
        run(p, C_PANEL, SH_SEL_L);
        run(p, bg, SH_PAD_L - SH_SEL_L);
        if (idx < sh->n && tr >= 0 && tr < FONT_S_H)
            text_row_s(p, st->shelf_names + st->shelf[idx].name, tr, SH_NAME_W, fg, bg);
        else
            run(p, bg, SH_NAME_W);
        run(p, bg, SH_SEL_EXT);
        run(p, C_PANEL, SH_BAR_GAP - SH_SEL_EXT);
        t = r - SH_LIST_Y - sh->thumb_y;
        run(p, t >= 0 && t < sh->thumb_h ? C_THUMB : C_TRACK, SH_BAR_W);
        run(p, C_PANEL, SH_PAD_R);
        return;
    }
    if (r == SH_LIST_Y - SH_RULE / 2 - 1 || r == SH_FOOT_Y - SH_RULE / 2 - 1) {   /* rules */
        run(p, C_PANEL, SH_SEL_L);
        run(p, C_RULE, SH_W - 2 * SH_SEL_L);
        run(p, C_PANEL, SH_SEL_L);
        return;
    }
    run(p, C_PANEL, SH_PAD_L);
    if (r >= SH_EDGE && r < SH_EDGE + SH_LINE && (tr = r - SH_EDGE - SH_TXT_Y) >= 0) {
        /* the header: LOAD FILM, then 24 and 36 at the right, the chosen one amber */
        text_row_s(p, "LOAD FILM", tr, SH_NAME_W - sh->roll_w, C_DIM, C_PANEL);
        text_row_s(p, "24", tr, 2 * FONT_S_DIGIT_W, st->shelf_roll == 24 ? C_FULL : C_FAINT, C_PANEL);
        run(p, C_PANEL, SH_ROLL_GAP);
        text_row_s(p, "36", tr, 2 * FONT_S_DIGIT_W, st->shelf_roll == 36 ? C_FULL : C_FAINT, C_PANEL);
    } else if (r >= SH_FOOT_Y && r < SH_FOOT_Y + SH_LINE && (tr = r - SH_FOOT_Y - SH_TXT_Y) >= 0) {
        /* the footer: the selected film's ISO, and its kind at the right */
        text_row_s(p, "ISO ", tr, sh->label_w, C_DIM, C_PANEL);
        text_row_s(p, sh->iso, tr, SH_NAME_W - sh->label_w - sh->kind_w, C_TEXT, C_PANEL);
        text_row_s(p, sh->kind, tr, sh->kind_w, C_DIM, C_PANEL);
    } else {
        run(p, C_PANEL, SH_NAME_W);
    }
    run(p, C_PANEL, SH_RIGHT);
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
    uint8_t name[NAME_MAX_N], cnt[CNT_MAX_N], dg[4];
    int nn = 0, nc = 0, name_w = 0, cnt_w = 0, cnt_dim = CNT_MAX_N, full = 0, blank_w = 0;
    int pw = 0, holes = 0, span = 0, margin = 0, r, i, clear, open;
    struct shelf sh;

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
        uint8_t rd[4];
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
    open = st->shelf && st->shelf_names && st->shelf_n > 0;
    clear = st->clear != 0;
    if (!nn && !nc && !open && !clear)
        return 0;                                       /* nothing to show: write nothing */

    if (nn || nc) {
        pw = PAD_L + name_w + (nn && nc ? GAP : 0) + cnt_w + PAD_R;
        for (holes = span = 0; span + (holes ? HOLE_PITCH : HOLE_W) <= pw - 2 * HOLE_MARGIN; holes++)
            span += holes ? HOLE_PITCH : HOLE_W;
        margin = (pw - span) >> 1;
    }

    /* The strip; when clearing, transparent from its end to the widest a strip can be. */
    for (r = 0; r < PANEL_H && (pw || clear); r++) {
        struct pen p;
        int tr = r - TEXT_Y, hr = r < BAND ? r - HOLE_Y : r - (PANEL_H - BAND) - HOLE_Y;
        p.d = bits + (PANEL_Y + r) * row_pixels + PANEL_X;
        p.has = 0;
        p.pend = 0;
        if (!pw) {
            /* nothing to show: only the clearing below */
        } else if (r == 0 || r == PANEL_H - 1) {        /* cut corners */
            if (clear) put(&p, C_CLEAR); else skip(&p);
            run(&p, C_PANEL, pw - 2);
            if (clear) put(&p, C_CLEAR);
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
        if (clear)
            run(&p, C_CLEAR, STRIP_MAX_W - pw);
        flush(&p);
    }

    /* The shelf, or where it was. */
    if (open)
        shelf_layout(&sh, st);
    for (r = 0; r < SH_H && (open || clear); r++) {
        struct pen p;
        p.d = bits + (SH_Y + r) * row_pixels + SH_X;
        p.has = 0;
        p.pend = 0;
        if (open)
            shelf_row(&p, &sh, r, clear);
        else
            run(&p, C_CLEAR, SH_W);
        flush(&p);
    }
    return 0;
}
