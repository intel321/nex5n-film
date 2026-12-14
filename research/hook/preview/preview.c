/* Host preview and write check for overlay.c (built with -DNEX5N_OVERLAY_TRACE, so every frame
 * store comes through the trace functions below).
 *
 *   preview <frame.raw | -> <out dir>
 *
 * frame.raw: a 640 x 480 RGBA4444 little-endian frame (e.g. a screen dump); "-" = transparent.
 * Writes <out dir>/<NN>_<name>.raw (the frame with the overlay drawn) for a few states (the strip,
 * and the film shelf from films.h at the top, middle and end of the list, 24 and 36, and the
 * clearing after it closes), then checks, for those states and some odd ones, that the renderer:
 *   - writes each pixel at most once, inside one box, and leaves every other pixel alone
 *     (the frame is pre-filled with a canary pattern);
 *   - never reads the frame: two different canaries give the same pixels in the box;
 *   - uses only aligned 32-bit stores, and copes with an odd base address and a wider stride;
 *   - writes nothing and returns -1 for formats and sizes it doesn't handle;
 *   - keeps the strip under 30k px and left of x 400, and the shelf in a fixed box under
 *     250 x 200 px that it fills; and that a clearing frame covers every pixel the widest strip
 *     and the open shelf can write.
 * Exit status 0 if every check passed. Built without NEX5N_OVERLAY_TRACE (e.g. for the camera's
 * CPU under qemu, to compare its frames with the host's), it only renders.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../overlay.h"
#include "../films.h"

#define W 640
#define H 480
#define STRIP_BOTTOM 47             /* the strip's rows are 8..46; the shelf's start below */

/* ---- the trace: counts stores per pixel ---- */
static uint16_t *t_base;
static long t_len, t_out, t_mis, t_st16, t_st32;
static uint8_t *t_cnt;

static void trace_px(uint16_t *p, uint16_t v)
{
    long i = (long)(p - t_base);
    if (i < 0 || i >= t_len) {
        t_out++;
        return;
    }
    t_cnt[i]++;
    *p = v;
}

void nex5n_overlay_trace16(uint16_t *p, uint16_t v)
{
    t_st16++;
    trace_px(p, v);
}

void nex5n_overlay_trace32(uint16_t *p, uint32_t v)
{
    t_st32++;
    if ((uintptr_t)p & 3)
        t_mis++;
    trace_px(p, (uint16_t)v);
    trace_px(p + 1, (uint16_t)(v >> 16));
}

static void trace_begin(uint16_t *base, long len)
{
    free(t_cnt);
    t_cnt = calloc((size_t)len, 1);
    t_base = base;
    t_len = len;
    t_out = t_mis = t_st16 = t_st32 = 0;
}

/* ---- checks ---- */
static int fails;

#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("  FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static uint16_t canary(long i, int which)
{
    uint32_t x = (uint32_t)i * 2654435761u + (which ? 0x9e3779b9u : 0x7f4a7c15u);
    return (uint16_t)(x >> 13);
}

struct box { int x0, y0, x1, y1; long n; };     /* x1, y1 exclusive; n = pixels written */

/* Draws st into a canary-filled frame with the given stride and base offset; checks writes are
 * once each, all inside the frame's own pixels, the rest untouched. Returns the frame (caller
 * frees) and the written box. */
static uint16_t *draw_checked(const struct nex5n_overlay_state *st, int stride, int off, int which,
                              struct box *b, int *ret)
{
    long len = (long)stride * H + off + 1, i;
    uint16_t *buf = malloc((size_t)len * 2);
    int x, y, maxc = 0;
    for (i = 0; i < len; i++)
        buf[i] = canary(i, which);
    trace_begin(buf, len);
    *ret = nex5n_overlay_draw(buf + off, stride, W, H, 7, st);
    CHECK(t_out == 0, "%ld stores outside the buffer", t_out);
    CHECK(t_mis == 0, "%ld misaligned 32-bit stores", t_mis);
    b->x0 = W; b->y0 = H; b->x1 = b->y1 = 0; b->n = 0;
    for (i = 0; i < len; i++) {
        if (t_cnt[i] > maxc)
            maxc = t_cnt[i];
        if (!t_cnt[i]) {
            if (buf[i] != canary(i, which)) {
                CHECK(0, "pixel %ld changed without a store", i);
                break;
            }
            continue;
        }
        y = (int)((i - off) / stride);
        x = (int)((i - off) % stride);
        CHECK(i >= off && x < W && y < H, "store at %ld is outside the frame's pixels", i);
        if (x < b->x0) b->x0 = x;
        if (y < b->y0) b->y0 = y;
        if (x >= b->x1) b->x1 = x + 1;
        if (y >= b->y1) b->y1 = y + 1;
        b->n++;
    }
    CHECK(maxc <= 1, "a pixel was written %d times", maxc);
    return buf;
}

static const char *show(const char *s) { return s ? s : "(null)"; }

/* The written set of the last check_state (stride 640), for the clearing check. */
static uint8_t *last_mask;

/* The full check of one state: two canaries, then an odd base and a wider stride. */
static void check_state(const struct nex5n_overlay_state *st)
{
    struct box a, b, c;
    int ra, rb, rc, x, y, bad = 0;
    long st16, st32;
    uint16_t *fa, *fb, *fc;
    uint8_t *ma, *mb, *mc;

    fa = draw_checked(st, W, 0, 0, &a, &ra);
    ma = t_cnt; t_cnt = 0;
    st16 = t_st16;
    st32 = t_st32;
    fb = draw_checked(st, W, 0, 1, &b, &rb);
    mb = t_cnt; t_cnt = 0;
    fc = draw_checked(st, 643, 1, 0, &c, &rc);       /* odd base address, odd stride */
    mc = t_cnt; t_cnt = 0;
    printf("{%s, %d, %d", show(st->film), st->frame, st->frames_per_roll);
    if (st->shelf_n || st->clear)
        printf(", shelf %d/%d roll %d%s", st->shelf_sel, st->shelf_n, st->shelf_roll,
               st->clear ? ", clear" : "");
    printf("}: returned %d; ", ra);
    if (a.n)
        printf("%ld px written once each, box (%d,%d)-(%d,%d) %dx%d = %d px, %ld stores "
               "(%ld x 32-bit, %ld x 16-bit)\n", a.n, a.x0, a.y0, a.x1 - 1, a.y1 - 1,
               a.x1 - a.x0, a.y1 - a.y0, (a.x1 - a.x0) * (a.y1 - a.y0), st16 + st32, st32, st16);
    else
        printf("nothing written\n");
    CHECK(ra == rb && ra == rc, "return values differ");
    for (y = 0; y < H && !bad; y++)
        for (x = 0; x < W && !bad; x++) {
            long i = (long)y * W + x, j = 1 + (long)y * 643 + x;
            if (ma[i] != mb[i] || ma[i] != mc[j]) {
                CHECK(0, "pixel (%d,%d): the written set depends on the frame or the stride", x, y);
                bad = 1;
            } else if (ma[i] && (fa[i] != fb[i] || fa[i] != fc[j])) {
                CHECK(0, "pixel (%d,%d): the value depends on the frame or the stride", x, y);
                bad = 1;
            }
        }
    CHECK(a.n == 0 || a.x1 <= 400, "the panel reaches x %d, near Sony's battery (~440)", a.x1);
    {   /* the strip's rows, and the shelf's below them */
        long strip = 0, shelf = 0;
        int sx0 = W, sy0 = H, sx1 = 0, sy1 = 0;
        for (y = 0; y < H; y++)
            for (x = 0; x < W; x++) {
                if (!ma[(long)y * W + x])
                    continue;
                if (y < STRIP_BOTTOM) {
                    strip++;
                    continue;
                }
                shelf++;
                if (x < sx0) sx0 = x;
                if (y < sy0) sy0 = y;
                if (x >= sx1) sx1 = x + 1;
                if (y >= sy1) sy1 = y + 1;
            }
        CHECK(strip <= (st->clear ? 16000 : 30000), "the strip's %ld px are over budget", strip);
        if (st->shelf_n > 0 && st->shelf && st->shelf_names) {
            long box = (long)(sx1 - sx0) * (sy1 - sy0);
            printf("  shelf box (%d,%d) %dx%d = %ld px, %ld written\n", sx0, sy0, sx1 - sx0, sy1 - sy0,
                   box, shelf);
            CHECK(sx1 - sx0 <= 250 && sy1 - sy0 <= 200, "the shelf's box is over 250 x 200");
            CHECK(shelf >= box - 4 && shelf <= box, "the shelf doesn't fill its box (cut corners only)");
            CHECK(sx0 == 8 && sy0 == 51, "the shelf moved from (8,51)");
        } else if (!st->clear) {
            CHECK(shelf == 0, "%ld px written below the strip with the shelf closed", shelf);
        }
    }
    free(fa); free(fb); free(fc);
    free(mb); free(mc);
    free(last_mask);
    last_mask = ma;
}

static void check_refused(int width, int height, int stride, int fmt, int null_st, int null_bits)
{
    static const struct nex5n_overlay_state st = { "PORTRA 400", 12, 36 };
    long len = (long)W * H * 2;
    uint16_t *buf = calloc((size_t)len, 2);
    int r;
    trace_begin(buf, len);
    r = nex5n_overlay_draw(null_bits ? 0 : buf, stride, width, height, fmt, null_st ? 0 : &st);
    printf("refuse %dx%d stride %d fmt %d%s%s: returned %d, %ld stores\n", width, height, stride, fmt,
           null_st ? " st=0" : "", null_bits ? " bits=0" : "", r, t_st16 + t_st32);
    CHECK(r == -1 && t_st16 + t_st32 == 0, "should return -1 and write nothing");
    free(buf);
}

#define SHELF(sel, roll) .shelf = nex5n_films, .shelf_names = nex5n_film_names, \
    .shelf_n = NEX5N_FILMS, .shelf_sel = (sel), .shelf_roll = (roll)

/* odd tables: names too long for the column, glyphs the font lacks, kinds and ISOs out of range */
static const char odd_names[] = "A NAME FAR TOO LONG FOR THE SHELF'S COLUMN\0lower {~} \xc9\0\0X";
static const struct nex5n_film odd_films[] = {
    { 0, 50000, 9 }, { 43, 0, NEX5N_CINE }, { 55, 1, NEX5N_BW }, { 56, 9999, NEX5N_XPRO },
};

int main(int argc, char **argv)
{
    static const struct nex5n_overlay_state shows[] = {
        { "PORTRA 400", 12, 36 },
        { "TRI-X 400", 0, 36 },
        { "CINESTILL 800T", 36, 36 },
        { "EKTAR 100", 7, 24 },
        { "LOMOGRAPHY X-PRO SLIDE 200", 125, 999 },
        { 0, 9, 36 },
        { 0, -1, 36 },
        { "PORTRA 400", 12, 36, SHELF(0, 36) },
        { "PORTRA 400", 12, 36, SHELF(7, 36) },
        { "PORTRA 400", 12, 36, SHELF(34, 24) },
        { "PORTRA 400", 12, 36, SHELF(34, 36) },
        { "PORTRA 400", 12, 36, SHELF(NEX5N_FILMS - 1, 24) },
        { "TRI-X 400", 0, 24, .clear = 1 },
    };
    static const char *names[] = { "portra400", "trix400", "cinestill800t", "ektar100",
                                   "long_name", "counter_only", "nothing",
                                   "shelf_top_36", "shelf_portra400_36", "shelf_mid_24",
                                   "shelf_mid_36", "shelf_end_24", "closed_clear" };
    static const struct nex5n_overlay_state odd[] = {
        { "PORTRA 400", 5000, -3 },
        { "portra 400", 3, 0 },
        { "ÉKTAR & co. ~{}", 1, 36 },
        { "   ", -5, 36 },
        { "", 0, 1 },
        { "'", -1, 36 },
        { "   I", -1, 0 },
        { "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW", 999, 999 },
        { 0, -1, 36, SHELF(3, 24) },                        /* the shelf alone */
        { 0, -1, 36, SHELF(-5, 12) },                       /* selection and roll out of range */
        { "TRI-X 400", 1, 24, SHELF(1000, 36), .clear = 1 },
        { 0, -1, 0, .clear = 1 },                           /* clearing alone */
        { "X", 1, 2, .shelf = odd_films, .shelf_names = odd_names, .shelf_n = 4, .shelf_sel = 0 },
        { "X", 1, 2, .shelf = odd_films, .shelf_names = odd_names, .shelf_n = 4, .shelf_sel = 1 },
        { "X", 1, 2, .shelf = odd_films, .shelf_names = odd_names, .shelf_n = 4, .shelf_sel = 3 },
        { "X", 1, 2, .shelf = odd_films, .shelf_names = odd_names, .shelf_n = 1, .shelf_sel = 0 },
        { "X", 1, 2, .shelf = odd_films, .shelf_names = 0, .shelf_n = 4 },   /* no names: closed */
        { "X", 1, 2, .shelf = 0, .shelf_names = odd_names, .shelf_n = 4 },   /* no table: closed */
    };
    uint16_t *frame = calloc(W * H, 2), *buf = malloc(W * H * 2);
    char path[512];
    unsigned i;

    if (argc != 3) {
        fprintf(stderr, "usage: %s <frame.raw | -> <out dir>\n", argv[0]);
        return 2;
    }
    if (strcmp(argv[1], "-")) {
        FILE *f = fopen(argv[1], "rb");
        if (!f || fread(frame, 2, W * H, f) != W * H) {
            fprintf(stderr, "%s: can't read a 640x480x2 frame\n", argv[1]);
            return 2;
        }
        fclose(f);
    }

    for (i = 0; i < sizeof shows / sizeof shows[0]; i++) {
        FILE *f;
        memcpy(buf, frame, W * H * 2);
        trace_begin(buf, W * H);
        nex5n_overlay_draw(buf, W, W, H, 7, &shows[i]);
        snprintf(path, sizeof path, "%s/%02u_%s.raw", argv[2], i + 1, names[i]);
        f = fopen(path, "wb");
        if (!f || fwrite(buf, 2, W * H, f) != W * H) {
            fprintf(stderr, "%s: can't write\n", path);
            return 2;
        }
        fclose(f);
    }

#ifndef NEX5N_OVERLAY_TRACE
    printf("rendered %u frames (built without NEX5N_OVERLAY_TRACE: no write check)\n",
           (unsigned)(sizeof shows / sizeof shows[0]));
    return 0;
#endif
    printf("== write check (canary-filled frames, stride 640 and 643 with an odd base) ==\n");
    for (i = 0; i < sizeof shows / sizeof shows[0]; i++)
        check_state(&shows[i]);
    printf("== odd states ==\n");
    for (i = 0; i < sizeof odd / sizeof odd[0]; i++)
        check_state(&odd[i]);
    {   /* a clearing frame covers all the widest strip and the open shelf write */
        static const struct nex5n_overlay_state widest = {
            "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW", 999, 999, SHELF(10, 36) };
        static const struct nex5n_overlay_state clearing = { "I", 0, 0, .clear = 1 };
        uint8_t *wide;
        long missed = 0, k;
        printf("== clearing ==\n");
        check_state(&widest);
        wide = last_mask;
        last_mask = 0;
        check_state(&clearing);
        for (k = 0; k < (long)W * H; k++)
            missed += wide[k] && !last_mask[k];
        printf("clearing misses %ld of the pixels the widest strip and the shelf write\n", missed);
        CHECK(missed == 0, "the clearing leaves %ld px of a wider strip or the shelf", missed);
        free(wide);
    }
    printf("== refusals ==\n");
    check_refused(W, H, W, 2, 0, 0);
    check_refused(W, H, W, 8, 0, 0);
    check_refused(W, H, W, 0, 0, 0);
    check_refused(320, 240, 320, 7, 0, 0);
    check_refused(W, H, 600, 1, 0, 0);
    check_refused(W, H, W, 1, 1, 0);
    check_refused(W, H, W, 1, 0, 1);
    {   /* format 1 draws the same as 7 */
        static const struct nex5n_overlay_state st = { "PORTRA 400", 12, 36 };
        uint16_t *b1 = calloc(W * H, 2), *b7 = calloc(W * H, 2);
        trace_begin(b1, W * H);
        CHECK(nex5n_overlay_draw(b1, W, W, H, 1, &st) == 0, "format 1 refused");
        trace_begin(b7, W * H);
        nex5n_overlay_draw(b7, W, W, H, 7, &st);
        CHECK(!memcmp(b1, b7, W * H * 2), "format 1 and 7 differ");
        printf("format 1: drawn, same pixels as format 7\n");
    }
    printf("%s\n", fails ? "SOME CHECKS FAILED" : "all checks passed");
    return fails ? 1 : 0;
}
