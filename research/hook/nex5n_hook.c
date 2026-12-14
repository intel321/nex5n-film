/* nex5n_hook.c: LD_PRELOAD library for the NEX-5N camera program im.elf (firmware 1.00).
 *
 * Interposes GRM_bitmapGetPhysicalAddress (libObj.so 0x3082a2). libObj calls its own GRM_*
 * exports through its PLT, so this definition wins. GRM's worker thread calls it once per frame
 * at libObj 0x59edea (Thumb blx, so the return address is libObj + 0x59edef), just before the
 * frame's address goes to the display (VDF). Only that call is touched: it locks the bitmap
 * (try only), draws the overlay (overlay.h) and unlocks. Every other call is forwarded as is.
 *
 * Rules: never block (lock timeout 0), no malloc, no locks held, re-entrant (a BitmapFrameBuffer's
 * GetPhysicalAddress calls GRM_bitmapGetPhysicalAddress again for its inner bitmap, through the
 * PLT, so this hook runs nested inside its own real call).
 *
 * /setting/env.txt (read by init when /setting/mode/dmode exists) preloads this library into every
 * program started at boot, not only im.elf: where libObj.so isn't loaded it resolves nothing,
 * logs nothing (unless NEX5N_LOG is "-", for a test from the shell) and draws nothing.
 *
 * Environment, read once at load:
 *   NEX5N_OFF       set (any value): forward only, draw nothing
 *   NEX5N_LOG       file to append diagnostics to ("-" = stderr); unset = silent
 *   NEX5N_FILM      film name for the overlay (default "PORTRA 400"), upper-cased, <= 23 chars
 *   NEX5N_ARM       one-shot arming file: in im.elf the hook draws only if this file exists, and
 *                   deletes it at load. A boot that goes wrong is then followed by a cold boot
 *                   with the hook passive (forwarding only). Once REARM_FRAMES frames are drawn,
 *                   the hook writes the file back, so a healthy boot stays armed for the next
 *                   cold boot. Unset = always armed.
 *   NEX5N_ROLL      the roll file, "frame roll lastkey FILM NAME" padded with spaces to 63
 *                   characters plus a newline (e.g. "12 36 1020289 PORTRA 400   ..."). The
 *                   installer creates it; the hook rewrites those 64 bytes in place after each photo
 *                   (never creates, truncates or grows it: /setting is FAT, and in-place writes
 *                   leave its allocation alone). Read at load, at each photo and every 64 drawn
 *                   frames, so a roll loaded from service mode is taken. Its film wins over
 *                   NEX5N_FILM.
 *   NEX5N_KEYS      0: leave every key alone (the lower-right soft key is the shelf's otherwise)
 *   NEX5N_SET       0: loading a film from the shelf leaves ISO, white balance and style alone
 *   NEX5N_MEM       TEST ONLY: file standing in for /dev/mem (the direct path below)
 *   NEX5N_FRAME_RA  TEST ONLY: hex offset of the frame call's return address in libObj.so
 *                   (default 59edef). The mock libObj in test/ can't put its call site there.
 *   NEX5N_TEST_KEYS TEST ONLY: shelf keys, "open down ok" (shelf.h; "-" = none; spaces or commas
 *                   between), one after each drawn frame, through shelf_key as a key thread would.
 *
 * The film shelf (shelf.h, films.h): shelf_key(key), from whatever thread delivers key presses,
 * opens, moves and closes it; the frame thread draws it below the strip. Its OK loads a new roll
 * through roll_write, applied by the next drawn frame or the next photo, whichever comes first.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#define NEX5N_FILM_SET                      /* films.h: what each film sets too */
#include "films.h"
#include "overlay.h"
#include "shelf.h"
#include "sonylibc.h"

#define EXPORT __attribute__((visibility("default")))

#define FRAME_RA_OFF 0x59edefu  /* libObj 0x59edea: blx (4 bytes) from Thumb code, | 1 */
#define FRAME_W 640
#define FRAME_H 480

/* The camera, 2026-12-13: at the frame call the bitmap is always already locked (try-lock -8, busy),
 * so the overlay goes straight into the plane's memory through /dev/mem, the way im.elf maps these
 * planes itself, uncached. Only the two OSD planes seen in the live dumps, only their 640 x 480 x 2
 * bytes, and only when the real call just reported that address for a 640 x 480 format-1/7 bitmap
 * with a 640-pixel stride. */
#define PLANE_BYTES (FRAME_W * FRAME_H * 2)        /* 0x96000, whole pages */
#define KERNEL_O_SYNC 010000                        /* 2.6.29 ARM: uncached /dev/mem mapping */
static const uint32_t plane_phys[2] = { 0x85929000u, 0x859bf000u };
static uint16_t *volatile plane_map[2];
static volatile uint32_t shown_phys;        /* the plane last drawn on, for the key thread */
static int mem_fd = -1;
static const char *mem_path = "/dev/mem";

/* grm::Bitmap virtual slots, as offsets from the object's vptr (libObj's exported wrappers call
 * the same slots). */
#define SLOT_RECT   0x10  /* void (bmp, int16_t **rect): *rect -> {x, y, w, h} */
#define SLOT_FORMAT 0x28  /* void (bmp, int *fmt) */
#define SLOT_PHYS   0x30  /* void (bmp, uint32_t *phys) */

typedef int (*getphys_fn)(void *, uint32_t *);
typedef int (*lock_fn)(void *, int, void **);
typedef int (*unlock_fn)(void *);
typedef int (*rowpix_fn)(void *, int16_t *);
typedef void (*slot_fn)(void *, void *);

static getphys_fn real_getphys;
static lock_fn real_lock;
static unlock_fn real_unlock;
static rowpix_fn real_rowpix;
static uintptr_t obj_base;          /* libObj.so load base, 0 = not found */
static uintptr_t frame_ra;          /* obj_base + frame_off; stays 0 when off (never matches) */
static uint32_t frame_off = FRAME_RA_OFF;
static volatile int enabled;        /* set by the constructor unless NEX5N_OFF */
static const char *log_path;
static const char *armed = "";      /* load-line note: "", " armed" or " DISARMED" */
static const char *arm_path;        /* set when armed by NEX5N_ARM: re-armed after a healthy run */
static volatile int rearmed;
#define REARM_FRAMES 300
static char film_buf[24];
static struct nex5n_overlay_state ov = { "PORTRA 400", 0, 36, nex5n_films, nex5n_film_names };

/* ---- the frame counter (camera, 2026-12-13: MprMonCtrl::ConPutWriteStill fired once per photo,
 * after the file was written, with its path: ms:/DCIM/102MSDCF/DSC00287.JPG) ---- */
#define DONE_SYM "_ZNK10MprMonCtrl16ConPutWriteStillEPN5MprIf13Cb_WriteStillE"
typedef long (*done_fn)(long, long);
static done_fn real_done;
static const char *roll_path;
static volatile int last_key = -1;          /* dir * 10000 + file number of the last photo counted */
static volatile unsigned roll_gen;          /* odd while a thread holds the roll (roll_claim) */
#define ROLL_BYTES 64                       /* the roll file's fixed size */
#define ROLL_RELOAD_FRAMES 64               /* re-read it every 64 drawn frames (a 64-byte read; the
                                             * screen redraws only when it changes, ~1 a second idle) */
static char roll_seen[ROLL_BYTES];          /* the roll file's content as last read or written */
static int roll_seen_n = -1;

/* ---- who changes the roll: one thread at a time, and none waits ----
 * The photo thread (counting a photo) and the frame thread (the shelf's load, the file's re-read)
 * take the roll with roll_claim, which makes roll_gen odd, and never wait for it: a thread that
 * can't take it leaves its work queued (a photo's key in photo_q; a load in load_req, which only
 * the key thread sets), and the holder does that work before it lets go (roll_work). */
#define PHOTO_Q 8                           /* a power of two */
static volatile int photo_q[PHOTO_Q];
static volatile unsigned photo_head;        /* written by the photo thread only */
static volatile unsigned photo_tail;        /* by the roll's holder only */
static volatile int load_req;               /* the shelf's OK: 0, or 1 + film | roll length << 8 */

/* ---- the film shelf: the key thread writes these, the frame thread reads them ---- */
static volatile int sh_open;                /* shown */
static volatile int sh_sel;                 /* the selected film in nex5n_films */
static volatile int sh_roll = 36;           /* the roll length to load */
static volatile int cur_film = -1;          /* the loaded roll's film in nex5n_films; -1 = none */
static volatile int roll_changed;           /* the strip may have shrunk: clear its box */
static int clear_left;                      /* drawn frames still to clear (frame thread only) */
#define CLEAR_FRAMES 4                      /* both OSD planes, twice */
static const char *test_keys;               /* NEX5N_TEST_KEYS, what's left of it */

enum { SK_API, SK_FMT, SK_SIZE, SK_LOCK, SK_DRAW, SK_N };
static const char *const sk_name[SK_N] = { "api", "fmt", "size", "lock", "draw" };
static uint16_t *plane_for(uint32_t phys)
{
    int i;
    void *p;
    for (i = 0; i < 2 && phys != plane_phys[i]; i++)
        ;
    if (i == 2)
        return 0;
    if (plane_map[i])
        return plane_map[i];
    if (mem_fd < 0)
        mem_fd = open(mem_path, O_RDWR | KERNEL_O_SYNC);
    if (mem_fd < 0)
        return 0;
    /* libsonyc's mmap: 32-bit offset, passed to mmap2 as an unsigned page number */
    p = mmap(0, PLANE_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, mem_fd, (off_t)phys);
    if (p == MAP_FAILED)
        return 0;
    plane_map[i] = p;
    return p;
}

static struct {
    volatile unsigned calls;        /* all calls; plain ++ (approximate across threads) */
    volatile unsigned frames;       /* frame calls (atomic) */
    volatile unsigned drawn;
    volatile unsigned direct;       /* of drawn: through /dev/mem, the lock being busy */
    volatile unsigned skip[SK_N];
    volatile unsigned emulated;     /* real function missing, did its job ourselves */
    volatile unsigned busy;         /* roll work left to the thread holding the roll */
} n;

static slot_fn slot(void *bmp, unsigned off)
{
    return *(slot_fn *)(*(char **)bmp + off);
}

/* ---- diagnostics: no stdio, no malloc; open/append/close per line ---- */

struct line { int n; char b[192]; };

static void put_s(struct line *l, const char *s)
{
    while (s && *s && l->n < (int)sizeof l->b - 1)
        l->b[l->n++] = *s++;
}

static void put_x(struct line *l, uint32_t v)
{
    char t[11];
    int i = 10;
    t[i] = 0;
    do t[--i] = "0123456789abcdef"[v & 15]; while ((v >>= 4) && i > 2);
    t[--i] = 'x';
    t[--i] = '0';
    put_s(l, t + i);
}

static void put_d(struct line *l, int v)
{
    char t[12];
    int i = 11;
    unsigned u = v < 0 ? -(unsigned)v : (unsigned)v;
    t[i] = 0;
    do t[--i] = '0' + u % 10; while ((u /= 10) && i > 1);
    if (v < 0)
        t[--i] = '-';
    put_s(l, t + i);
}

static void put_kv(struct line *l, const char *k, int v)
{
    put_s(l, k);
    put_d(l, v);
}

/* The camera's /tmp is flash (FAT, shared with Sony's /log), and the log survives restarts: each
 * cold boot of im.elf moves it to NEX5N_LOG.1, and a process writes at most LOG_MAX_LINES lines.
 * So the two files stay under ~2 x 400 KB. */
#define LOG_MAX_LINES 2000
static volatile unsigned log_lines;

static void log_line(struct line *l)
{
    const char *p = log_path;
    int fd;
    if (!p)
        return;
    if (__sync_add_and_fetch(&log_lines, 1) > LOG_MAX_LINES)
        return;
    l->b[l->n++] = '\n';
    if (p[0] == '-' && !p[1]) {
        write(2, l->b, l->n);
        return;
    }
    fd = open(p, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        write(fd, l->b, l->n);
        close(fd);
    }
}

static void put_counts(struct line *l)
{
    int i;
    put_kv(l, " calls=", n.calls);
    put_kv(l, " frames=", n.frames);
    put_kv(l, " drawn=", n.drawn);
    put_kv(l, " direct=", n.direct);
    for (i = 0; i < SK_N; i++) {
        put_s(l, " skip_");
        put_kv(l, sk_name[i], n.skip[i]);
    }
    if (n.emulated)
        put_kv(l, " emulated=", n.emulated);
    if (n.busy)
        put_kv(l, " roll_busy=", n.busy);
}

/* ---- set-up ---- */

static int ends_with_libobj(const char *s)
{
    const char *e = "libObj.so";
    int ls = 0, le = 9;
    while (s[ls])
        ls++;
    if (ls < le || (ls > le && s[ls - le - 1] != '/'))
        return 0;
    for (s += ls - le; *e; s++, e++)
        if (*s != *e)
            return 0;
    return 1;
}

static void resolve(void)
{
    Dl_info info;
    void *p = dlsym(RTLD_NEXT, "GRM_bitmapGetPhysicalAddress");
    real_lock = (lock_fn)dlsym(RTLD_NEXT, "GRM_bitmapWriteLockBits");
    real_unlock = (unlock_fn)dlsym(RTLD_NEXT, "GRM_bitmapWriteUnlockBits");
    real_rowpix = (rowpix_fn)dlsym(RTLD_NEXT, "GRM_bitmapGetRowPixelCount");
    real_done = (done_fn)dlsym(RTLD_NEXT, DONE_SYM);
    /* The real function lives in libObj: its dladdr gives libObj's name and base. The frame call
     * comes from libObj too, so "ra == base + offset" is the same test as dladdr(ra) + compare,
     * without a dladdr per call. */
    if (p && dladdr(p, &info) && info.dli_fname && ends_with_libobj(info.dli_fname)) {
        obj_base = (uintptr_t)info.dli_fbase;
        if (enabled)
            frame_ra = obj_base + frame_off;
    }
    real_getphys = (getphys_fn)p;
}

static uint32_t parse_hex(const char *s)
{
    uint32_t v = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    for (;; s++) {
        int c = *s, d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return v;
        v = v << 4 | d;
    }
}

/* ---- the roll file ---- */

static int parse_int(const char **p, const char *e, int *out)
{
    const char *s = *p;
    int v = 0, any = 0, neg = 0;
    while (s < e && *s == ' ')
        s++;
    if (s < e && *s == '-')
        neg = 1, s++;
    while (s < e && *s >= '0' && *s <= '9' && v < 100000000)
        v = v * 10 + (*s++ - '0'), any = 1;
    *p = s;
    *out = neg ? -v : v;
    return any;
}

/* the film's place in nex5n_films, -1 if it isn't there */
static int film_index(const char *name)
{
    int i;
    for (i = 0; name && i < NEX5N_FILMS; i++) {
        const char *a = name, *b = nex5n_film_names + nex5n_films[i].name;
        while (*a && *a == *b)
            a++, b++;
        if (*a == *b)
            return i;
    }
    return -1;
}

/* "frame roll lastkey FILM NAME\n" -> the overlay state. From the constructor, or the roll's
 * holder. Returns 1 if it parsed. */
static int roll_apply(const char *b, int n)
{
    const char *p = b, *e = b + n;
    int frame, roll, key, i = 0;
    if (!parse_int(&p, e, &frame) || !parse_int(&p, e, &roll) || !parse_int(&p, e, &key))
        return 0;
    while (p < e && *p == ' ')
        p++;
    if (roll < 0 || roll > 999 || frame < -1 || frame > 999)
        return 0;
    for (; p < e && *p != '\n' && *p != '\r' && i < (int)sizeof film_buf - 1; p++) {
        char c = *p;
        film_buf[i++] = (c >= 'a' && c <= 'z') ? c - 32 : (c >= ' ' && c <= '~') ? c : ' ';
    }
    while (i > 0 && film_buf[i - 1] == ' ')
        i--;                                    /* the padding */
    if (i) {
        film_buf[i] = 0;
        ov.film = film_buf;
        cur_film = film_index(film_buf);
    }
    ov.frames_per_roll = roll;
    ov.frame = frame;
    last_key = key;
    roll_changed = 1;
    return 1;
}

static int roll_read(char *b, int cap)
{
    int fd, n;
    if (!roll_path || (fd = open(roll_path, O_RDONLY)) < 0)
        return -1;
    n = read(fd, b, cap);
    close(fd);
    return n;
}

/* take the roll file if it changed since we last read or wrote it (a roll loaded from service
 * mode). g: the roll_gen value the caller holds (roll_claim). */
static void roll_sync(unsigned g, const char *why)
{
    char b[64];
    int n, i;
    n = roll_read(b, sizeof b);
    if (n <= 0 || roll_gen != g)
        return;
    if (n == roll_seen_n) {
        for (i = 0; i < n && b[i] == roll_seen[i]; i++)
            ;
        if (i == n)
            return;                             /* unchanged, or our own write */
    }
    if (roll_gen != g || !roll_apply(b, n))
        return;
    for (i = 0; i < n; i++)
        roll_seen[i] = b[i];
    roll_seen_n = n;
    if (log_path) {
        struct line l;
        l.n = 0;
        put_s(&l, "[nex5n] roll loaded at=");
        put_s(&l, why);
        put_kv(&l, " frame=", ov.frame);
        put_kv(&l, "/", ov.frames_per_roll);
        put_s(&l, " film=");
        put_s(&l, ov.film);
        log_line(&l);
    }
}

static void roll_write(void)
{
    struct line l;
    int fd;
    const char *f = ov.film ? ov.film : "";
    l.n = 0;
    put_kv(&l, "", ov.frame);
    put_kv(&l, " ", ov.frames_per_roll);
    put_kv(&l, " ", last_key);
    put_s(&l, " ");
    put_s(&l, f);
    if (l.n > ROLL_BYTES - 1)
        l.n = ROLL_BYTES - 1;
    while (l.n < ROLL_BYTES - 1)
        l.b[l.n++] = ' ';
    l.b[l.n++] = '\n';
    {
        int i;
        for (i = 0; i < l.n; i++)
            roll_seen[i] = l.b[i];
        roll_seen_n = l.n;
    }
    if (!roll_path || (fd = open(roll_path, O_WRONLY)) < 0)
        return;                                 /* no file, no write: only the installer creates it */
    write(fd, l.b, l.n);
    close(fd);
}

/* the photo's key from its path: dir * 10000 + file number ("...102MSDCF...DSC00287.JPG"), -1 if
 * none. ASCII or UTF-16 ("B\0:\0..."), at most 100 characters, printable only. */
static int path_key(const char *p)
{
    char s[104];
    int n = 0, i, step, dot = -1, dir = 0, v = 0, j;
    if (!p)
        return -1;
    step = (p[0] && !p[1] && p[2]) ? 2 : 1;
    for (i = 0; i < 200 && n < 100; i += step) {
        char c = p[i];
        if (c < ' ' || c > '~')
            break;
        s[n++] = c;
    }
    for (i = 0; i < n; i++)
        if (s[i] == '.')
            dot = i;
        else if (i >= 3 && i + 4 < n && s[i] == 'M' && s[i + 1] == 'S' && s[i + 2] == 'D' &&
                 s[i + 3] == 'C' && s[i + 4] == 'F' && s[i - 1] >= '0' && s[i - 1] <= '9' &&
                 s[i - 2] >= '0' && s[i - 2] <= '9' && s[i - 3] >= '0' && s[i - 3] <= '9')
            dir = (s[i - 3] - '0') * 100 + (s[i - 2] - '0') * 10 + (s[i - 1] - '0');
    if (dot < 1)
        return -1;
    for (j = dot; j > 0 && dot - j < 4 && s[j - 1] >= '0' && s[j - 1] <= '9'; j--)
        ;
    if (j == dot)
        return -1;
    for (i = j; i < dot; i++)
        v = v * 10 + (s[i] - '0');
    return dir * 10000 + v;
}

/* ---- the roll's holder ---- */

static int roll_claim(unsigned *g)
{
    unsigned v = roll_gen;
    if ((v & 1) || !__sync_bool_compare_and_swap(&roll_gen, v, v + 1))
        return 0;
    *g = v + 1;
    return 1;
}

/* one photo, by the roll's holder: the roll file first, if it changed from outside */
static void count_photo(int key, unsigned g)
{
    roll_sync(g, "photo");
    if (key == last_key)
        return;                                 /* the same photo's other file (RAW + JPEG) */
    last_key = key;
    if (ov.frame < 0)
        ov.frame = 0;
    if (ov.frames_per_roll <= 0 || ov.frame < ov.frames_per_roll)
        ov.frame++;
    roll_write();
    if (log_path) {
        struct line l;
        l.n = 0;
        put_kv(&l, "[nex5n] photo key=", key);
        put_kv(&l, " frame=", ov.frame);
        put_kv(&l, "/", ov.frames_per_roll);
        log_line(&l);
    }
}

/* the shelf's OK, by the roll's holder: frame 0 of a new roll; lastkey stays the last photo's,
 * so the next photo counts as 1 */
static void shelf_apply(int req)
{
    int f = (req & 0xff) - 1;
    if (f < 0 || f >= NEX5N_FILMS)
        return;
    ov.film = nex5n_film_names + nex5n_films[f].name;
    ov.frames_per_roll = req >> 8;
    ov.frame = 0;
    cur_film = f;
    roll_changed = 1;
    roll_write();
    if (log_path) {
        struct line l;
        l.n = 0;
        put_s(&l, "[nex5n] roll loaded at=shelf");
        put_kv(&l, " frame=", ov.frame);
        put_kv(&l, "/", ov.frames_per_roll);
        put_s(&l, " film=");
        put_s(&l, ov.film);
        put_kv(&l, " lastkey=", last_key);
        log_line(&l);
    }
}

/* the photo thread: queue a photo for the roll's holder */
static void photo_push(int key)
{
    unsigned h = photo_head;
    if (h - photo_tail >= PHOTO_Q) {            /* only if the holder were stuck */
        if (log_path) {
            struct line l;
            l.n = 0;
            put_kv(&l, "[nex5n] photo key=", key);
            put_s(&l, " LOST (queue full)");
            log_line(&l);
        }
        return;
    }
    photo_q[h & (PHOTO_Q - 1)] = key;
    __sync_add_and_fetch(&photo_head, 1);       /* a full barrier: the key is in place first */
}

/* Takes the roll if it's free and does what's queued: the re-read (reload: the frame thread,
 * every ROLL_RELOAD_FRAMES drawn frames, so a roll loaded from service mode shows), a shelf load,
 * then the photos. Looks again after letting go, so work queued meanwhile isn't left behind. */
static void roll_work(int reload)
{
    unsigned g;
    while (reload || load_req || photo_head != photo_tail) {
        int req;
        if (!roll_claim(&g)) {
            __sync_fetch_and_add(&n.busy, 1);   /* the holder will do it */
            return;
        }
        if (reload)
            roll_sync(g, "frames");
        reload = 0;
        if ((req = __sync_lock_test_and_set(&load_req, 0)) != 0)
            shelf_apply(req);
        while (photo_tail != photo_head) {
            unsigned t = photo_tail;
            int key;
            __sync_synchronize();               /* the key after its head */
            key = photo_q[t & (PHOTO_Q - 1)];
            photo_tail = t + 1;
            count_photo(key, g);
        }
        __sync_add_and_fetch(&roll_gen, 1);     /* let go */
    }
}

/* ---- the film shelf ---- */

/* The shelf's entry point (shelf.h), from whatever thread delivers key presses. Only the shelf's
 * own state changes here; an OK leaves its load in load_req, for the next drawn frame or photo.
 * UP and DOWN wrap around the list. Returns 1 if the shelf used the key. */
static int shelf_key(int key)
{
    int s, last = NEX5N_FILMS - 1;
    if (!frame_ra)
        return 0;                               /* not drawing (off, disarmed, not im.elf) */
    if (!sh_open) {
        if (key != NEX5N_KEY_OPEN)
            return 0;
        s = cur_film;
        sh_sel = s >= 0 && s <= last ? s : 0;
        sh_roll = ov.frames_per_roll == 24 ? 24 : 36;
        __sync_synchronize();                   /* the selection before the shelf */
        sh_open = 1;
        return 1;
    }
    switch (key) {
    case NEX5N_KEY_OPEN:
        break;
    case NEX5N_KEY_UP:
        s = sh_sel;
        sh_sel = s > 0 ? s - 1 : last;
        break;
    case NEX5N_KEY_DOWN:
        s = sh_sel;
        sh_sel = s < last ? s + 1 : 0;
        break;
    case NEX5N_KEY_LEFT:
        sh_roll = 24;
        break;
    case NEX5N_KEY_RIGHT:
        sh_roll = 36;
        break;
    case NEX5N_KEY_ROLL:
        sh_roll = sh_roll == 24 ? 36 : 24;
        break;
    case NEX5N_KEY_OK:
        load_req = (sh_sel + 1) | sh_roll << 8;
        sh_open = 0;
        break;
    case NEX5N_KEY_BACK:
        sh_open = 0;
        break;
    default:
        return 0;
    }
    return 1;
}

/* the frame thread, before each draw: the queued roll work, then the shelf into the overlay */
static void shelf_frame(void)
{
    static int was_open;
    int open = sh_open;
    if (load_req || photo_head != photo_tail)
        roll_work(0);
    if (__sync_lock_test_and_set(&roll_changed, 0))
        clear_left = CLEAR_FRAMES;
    if (open != was_open) {
        was_open = open;
        if (!open)
            clear_left = CLEAR_FRAMES;
        if (log_path) {
            struct line l;
            l.n = 0;
            put_s(&l, open ? "[nex5n] shelf open" : "[nex5n] shelf closed");
            if (open) {
                put_kv(&l, " sel=", sh_sel);
                put_s(&l, " film=");
                put_s(&l, nex5n_film_names + nex5n_films[sh_sel].name);
            }
            log_line(&l);
        }
    }
    ov.shelf_sel = sh_sel;
    ov.shelf_roll = sh_roll;
    ov.shelf_n = open ? NEX5N_FILMS : 0;
    ov.clear = clear_left > 0;
}

/* NEX5N_TEST_KEYS: the next key, after a drawn frame */
static void test_key_next(void)
{
    static const char names[][6] = { "open", "up", "down", "left", "right", "roll", "ok", "back" };
    const char *s = test_keys;
    int i, len, used;
    for (len = 0; s[len] && s[len] != ' ' && s[len] != ','; len++)
        ;
    test_keys = s[len] ? s + len + 1 : 0;
    for (i = 0; i < (int)(sizeof names / sizeof names[0]); i++) {
        int k = 0;
        while (k < len && names[i][k] == s[k])
            k++;
        if (k == len && !names[i][k])
            break;
    }
    if (i == (int)(sizeof names / sizeof names[0]))
        return;                                 /* "-": no key this time */
    used = shelf_key(NEX5N_KEY_OPEN + i);
    if (log_path) {
        struct line l;
        l.n = 0;
        put_s(&l, "[nex5n] test key ");
        put_s(&l, names[i]);
        put_s(&l, used ? " used" : " passed on");
        log_line(&l);
    }
}

/* libmpr calls this through its PLT when a still has been written (FeaCore's ProcCbWriteStill):
 * cb[0] is the error, cb[8] the written file's path. */
EXPORT long _ZNK10MprMonCtrl16ConPutWriteStillEPN5MprIf13Cb_WriteStillE(long self, long cb)
{
    const uint32_t *w = (const uint32_t *)cb;
    done_fn real = real_done;
    long r;
    int key;

    if (!real)
        real = real_done = (done_fn)dlsym(RTLD_NEXT, DONE_SYM);
    r = real ? real(self, cb) : 0;
    if (!enabled || !w || w[0] != 0 || !w[8])
        return r;
    key = path_key((const char *)w[8]);
    if (key < 0)
        return r;                               /* no file number */
    photo_push(key);
    roll_work(0);
    return r;
}

/* ---- keys (camera, 2026-12-13, research/hook/keyprobe): every key reaches the app through
 * libObj's AbstractUtilityManager::pushEvent(Event *), called through libObj's PLT on
 * InputService's thread. The Event's id is at +4: 0x15GGKKKA, A = 2 press, 1 release, 4 repeat
 * (arrows only). PLAY never comes this way. The Event belongs to whoever has it: forwarded, the
 * app's queue frees it; dropped, we free it as InputService's own error path does
 * (Event::~Event, then operator delete). Never wait here: InputService holds a semaphore.
 *
 * The lower-right soft key (DELETE) is the shelf's: a press opens it, another closes it; Sony
 * never sees that key (the owner's choice, 2026-12-13: its Help Guide and playback delete go).
 * Holding it couldn't work: its release came ~0.3 s after the press however long it was held.
 * Open shelf: up/down and the wheel move, left/right pick 24/36, the centre loads the roll,
 * MENU or DELETE close it; their events are dropped. The shutter (half or full) closes it and goes
 * on to Sony, as does every other key (POWER, MOVIE, ...). ---- */
#define PUSH_SYM "_ZN22AbstractUtilityManager9pushEventEP5Event"
enum {
    EV_S1 = 0x15010010, EV_S1B = 0x15010020, EV_S2 = 0x15010030, EV_MENU = 0x15010070,
    EV_ENTER = 0x15010080, EV_UP = 0x15010090, EV_DOWN = 0x150100a0, EV_RIGHT = 0x150100b0,
    EV_LEFT = 0x150100c0, EV_DELETE = 0x150100d0, EV_WHEEL_R = 0x15070070, EV_WHEEL_L = 0x15070080,
};
typedef void (*push_fn)(void *, void *);
typedef void (*evfree_fn)(void *);
static push_fn real_push;
static evfree_fn ev_dtor, op_delete;
static int keys_on;                         /* the constructor: on, armed, all three found */
static volatile int key_busy;               /* one thread in key_event at a time; others pass */
static uint32_t swallow;                    /* drop the next release of this key (it closed the
                                             * shelf, whose press we kept from Sony) */
static unsigned keys_used;

static void ev_free(void *ev)
{
    ev_dtor(ev);
    op_delete(ev);
}

/*
 * Loading a film sets the camera as M-Film does on a Canon: ISO, white balance (colour
 * temperature) and Creative Style, from films.h's nex5n_film_set (presets/PRESETS.md's values).
 * Each is the request Sony's own menu makes (setprobe/README.md): a ParamList of PrmNumbers
 * through AbstractUtilityManager::createRequestModelExecuteEvent for model/CAMERA (0xb), command
 * event 0x1200b000 + cmd, byte +9 = 1 (wake the main loop), then pushed like a key. The CAMERA
 * model runs it on the main thread; nothing here waits.
 *   ISO   cmd 0x3f {0x1ed: code}
 *   WB    cmd 0x12 {0x136: 0xe (C.Temp./Filter), 0x139: 0, 0x13c: 0 (no shift), 0x13f: 100 K}
 *   Style cmd 0x26 {0x17f: style, 0x182: contrast, 0x185: saturation, 0x188: sharpness}
 */
typedef void *(*new_fn)(unsigned);
typedef void *(*plc_fn)(void *);
typedef void *(*num_fn)(void *, int);
typedef int (*add_fn)(void *, unsigned long, void *);
typedef void *(*cre_fn)(void *, int, unsigned long, void *);
static new_fn op_new;
static plc_fn list_ctor;
static num_fn num_ctor;
static add_fn list_add;
static cre_fn create_req;
static int set_on;

/* one model/CAMERA request: n (key, value) pairs; 1 when pushed */
static int camera_request(void *self, unsigned cmd, const int *kv, int n)
{
    void *list = op_new(8), *ev;
    int i;
    if (!list)
        return 0;
    list_ctor(list);
    for (i = 0; i < n; i++) {
        void *num = op_new(0x10);
        if (!num)
            return 0;                           /* (out of memory: the list leaks) */
        num_ctor(num, kv[2 * i + 1]);
        list_add(list, (unsigned long)kv[2 * i], num);
    }
    ev = create_req(0, 0xb, 0x1200b000u + cmd, list);
    if (!ev)
        return 0;
    ((unsigned char *)ev)[9] = 1;
    real_push(self, ev);                        /* the queue owns it and its list now */
    return 1;
}

static void film_settings(void *self, int film)
{
    const struct nex5n_film_set *f;
    struct line l;
    int iso[2], wb[8], st[8], sent = 0;
    if (!set_on || film < 0 || film >= NEX5N_FILMS)
        return;
    f = &nex5n_film_set[film];
    iso[0] = 0x1ed, iso[1] = f->iso;
    wb[0] = 0x136, wb[1] = 0xe, wb[2] = 0x139, wb[3] = 0, wb[4] = 0x13c, wb[5] = 0, wb[6] = 0x13f, wb[7] = f->kelvin;
    st[0] = 0x17f, st[1] = f->style, st[2] = 0x182, st[3] = f->contrast;
    st[4] = 0x185, st[5] = f->saturation, st[6] = 0x188, st[7] = f->sharpness;
    sent += camera_request(self, 0x3f, iso, 1);
    sent += camera_request(self, 0x12, wb, 4);
    sent += camera_request(self, 0x26, st, 4);
    if (!log_path)
        return;
    l.n = 0;
    put_kv(&l, "[nex5n] set film=", film);
    put_s(&l, " iso=");
    put_x(&l, f->iso);
    put_kv(&l, " kelvin=", f->kelvin * 100);
    put_kv(&l, " style=", f->style);
    put_kv(&l, " ", f->contrast);
    put_kv(&l, " ", f->saturation);
    put_kv(&l, " ", f->sharpness);
    put_kv(&l, " sent=", sent);
    log_line(&l);
}

/* the key thread: show the shelf's change now, in the plane last shown (Sony redraws only when
 * something of its own changes). Drawing races the frame thread's at worst for one frame. */
static void redraw_now(void)
{
    struct nex5n_overlay_state o;
    uint32_t phys = shown_phys;
    uint16_t *bits;
    int i, open = sh_open;
    for (i = 0; i < 2 && phys != plane_phys[i]; i++)
        ;
    if (i == 2 || !(bits = plane_map[i]))
        return;                                 /* only planes the frame thread already mapped */
    o = ov;
    o.shelf_sel = sh_sel;
    o.shelf_roll = sh_roll;
    o.shelf_n = open ? NEX5N_FILMS : 0;
    o.clear = !open;                            /* closing: take the panel off */
    nex5n_overlay_draw(bits, FRAME_W, FRAME_W, FRAME_H, 1, &o);
}

static void key_log(const char *what, uint32_t id, unsigned dt)
{
    struct line l;
    if (!log_path)
        return;
    l.n = 0;
    put_s(&l, "[nex5n] key ");
    put_s(&l, what);
    put_s(&l, " ev=");
    put_x(&l, id);
    if (dt)
        put_kv(&l, " held_ms=", (int)dt);
    put_kv(&l, " sel=", sh_sel);
    put_kv(&l, " roll=", sh_roll);
    log_line(&l);
}

/* 1: the event was dropped; 0: the caller forwards it. Key events (0x15......) only. */
static int key_event(void *self, void *ev, uint32_t id)
{
    uint32_t base = id & ~0xfu, act = id & 0xfu;
    int k;

    if (base == EV_DELETE && frame_ra) {        /* the shelf's own key, never Sony's */
        if (act == 2) {
            if (!sh_open && shelf_key(NEX5N_KEY_OPEN))
                key_log("soft key: shelf open", id, 0);
            else if (sh_open && shelf_key(NEX5N_KEY_BACK))
                key_log("soft key: shelf closed", id, 0);
            redraw_now();
        }
        ev_free(ev);
        keys_used++;
        return 1;
    }
    if (sh_open) {
        switch (base) {
        case EV_UP: case EV_WHEEL_L: k = NEX5N_KEY_UP; break;
        case EV_DOWN: case EV_WHEEL_R: k = NEX5N_KEY_DOWN; break;
        case EV_LEFT: k = NEX5N_KEY_LEFT; break;
        case EV_RIGHT: k = NEX5N_KEY_RIGHT; break;
        case EV_ENTER: k = NEX5N_KEY_OK; break;
        case EV_MENU: k = NEX5N_KEY_BACK; break;
        case EV_S1: case EV_S1B: case EV_S2:
            shelf_key(NEX5N_KEY_BACK);          /* shooting always wins */
            key_log("shutter: shelf closed", id, 0);
            redraw_now();
            return 0;
        default:
            return 0;                           /* POWER, MOVIE, lens, USB, ...: Sony's */
        }
        if (act == 2 || act == 4 || base == EV_WHEEL_R || base == EV_WHEEL_L) {
            shelf_key(k);
            if (!sh_open) {
                swallow = base;                 /* its release comes after the shelf closed */
                key_log(k == NEX5N_KEY_OK ? "ok: roll loaded" : "back: shelf closed", id, 0);
                if (k == NEX5N_KEY_OK)
                    film_settings(self, sh_sel);
            }
            redraw_now();
        }
        ev_free(ev);
        keys_used++;
        return 1;
    }
    if (swallow && base == swallow && act == 1) {
        swallow = 0;
        ev_free(ev);
        keys_used++;
        return 1;
    }
    return 0;
}

EXPORT void _ZN22AbstractUtilityManager9pushEventEP5Event(void *self, void *ev)
{
    push_fn real = real_push;
    uint32_t id;
    int k;
    if (!real)
        real = real_push = (push_fn)dlsym(RTLD_NEXT, PUSH_SYM);
    if (!real)
        return;                                 /* can't happen: the real one is what calls us */
    if (!keys_on || !ev || !enabled) {
        real(self, ev);
        return;
    }
    id = *(const uint32_t *)((const char *)ev + 4);
    if ((id >> 24) != 0x15) {
        real(self, ev);                         /* the common case: not a key */
        return;
    }
    if (__sync_lock_test_and_set(&key_busy, 1)) {
        real(self, ev);                         /* another thread is in there: pass */
        return;
    }
    k = key_event(self, ev, id);
    __sync_lock_release(&key_busy);
    if (!k)
        real(self, ev);
}

__attribute__((constructor)) static void nex5n_init(void)
{
    const char *v;
    struct line l;
    l.n = 0;

    log_path = getenv("NEX5N_LOG");
    if (log_path && !*log_path)
        log_path = 0;
    if ((v = getenv("NEX5N_FRAME_RA")) && *v)
        frame_off = parse_hex(v);
    if ((v = getenv("NEX5N_MEM")) && *v)
        mem_path = v;
    if ((v = getenv("NEX5N_FILM")) && *v) {
        int i;
        for (i = 0; v[i] && i < (int)sizeof film_buf - 1; i++) {
            char c = v[i];
            film_buf[i] = (c >= 'a' && c <= 'z') ? c - 32 : (c >= ' ' && c <= '~') ? c : ' ';
        }
        film_buf[i] = 0;
        ov.film = film_buf;
    }
    enabled = !getenv("NEX5N_OFF");
    resolve();
    if (obj_base && (v = getenv("NEX5N_ROLL")) && *v) {
        char b[64];
        int n;
        roll_path = v;
        n = roll_read(b, sizeof b);
        if (n > 0 && roll_apply(b, n)) {
            int i;
            for (i = 0; i < n; i++)
                roll_seen[i] = b[i];
            roll_seen_n = n;
        }
    }
    cur_film = film_index(ov.film);
    roll_changed = 0;
    if ((v = getenv("NEX5N_TEST_KEYS")) && *v)
        test_keys = v;
    if (!obj_base) {
        /* not im.elf: silent, unless logging to stderr (a test from the shell) */
        if (log_path && !(log_path[0] == '-' && !log_path[1]))
            log_path = 0;
    } else if (log_path && !(log_path[0] == '-' && !log_path[1])) {
        /* im.elf's start (a cold boot): the last boot's log becomes NEX5N_LOG.1 */
        char old[96];
        int i;
        for (i = 0; log_path[i] && i < (int)sizeof old - 3; i++)
            old[i] = log_path[i];
        if (!log_path[i]) {
            old[i] = '.';
            old[i + 1] = '1';
            old[i + 2] = 0;
            rename(log_path, old);
        }
    }
    if (obj_base && enabled && (v = getenv("NEX5N_ARM")) && *v) {
        if (access(v, F_OK) == 0 && unlink(v) == 0) {
            armed = " armed";
            arm_path = v;
        } else {
            enabled = 0;
            frame_ra = 0;
            armed = " DISARMED";
        }
    }

    real_push = (push_fn)dlsym(RTLD_NEXT, PUSH_SYM);
    if (obj_base && enabled && frame_ra && !((v = getenv("NEX5N_KEYS")) && v[0] == '0')) {
        ev_dtor = (evfree_fn)dlsym(RTLD_DEFAULT, "_ZN5EventD1Ev");
        op_delete = (evfree_fn)dlsym(RTLD_DEFAULT, "_ZdlPv");
        keys_on = real_push && ev_dtor && op_delete;
        op_new = (new_fn)dlsym(RTLD_DEFAULT, "_Znwj");
        list_ctor = (plc_fn)dlsym(RTLD_DEFAULT, "_ZN9ParamListC1Ev");
        num_ctor = (num_fn)dlsym(RTLD_DEFAULT, "_ZN9PrmNumberC1Ei");
        list_add = (add_fn)dlsym(RTLD_DEFAULT, "_ZN9ParamList3addEmP9ParamBase");
        create_req = (cre_fn)dlsym(RTLD_DEFAULT,
                                   "_ZN22AbstractUtilityManager30createRequestModelExecuteEventEimP9ParamList");
        set_on = keys_on && op_new && list_ctor && num_ctor && list_add && create_req &&
                 !((v = getenv("NEX5N_SET")) && v[0] == '0');
    }

    if (!log_path)
        return;
    put_kv(&l, "[nex5n] load pid=", (int)getpid());
    put_s(&l, enabled ? " on" : " OFF");
    put_s(&l, armed);
    put_s(&l, " libObj=");
    put_x(&l, obj_base);
    put_s(&l, " frame_ra=");
    put_x(&l, frame_ra);
    put_s(&l, " (+");
    put_x(&l, frame_off);
    put_s(&l, ") GetPhys=");
    put_x(&l, (uintptr_t)real_getphys);
    put_s(&l, " Lock=");
    put_x(&l, (uintptr_t)real_lock);
    put_s(&l, " Unlock=");
    put_x(&l, (uintptr_t)real_unlock);
    put_s(&l, " RowPix=");
    put_x(&l, (uintptr_t)real_rowpix);
    put_s(&l, " film=");
    put_s(&l, ov.film);
    put_kv(&l, " frame=", ov.frame);
    put_kv(&l, "/", ov.frames_per_roll);
    put_s(&l, real_done ? " counter" : " (no libmpr: no counter)");
    put_s(&l, keys_on ? " keys" : " (no keys)");
    put_s(&l, set_on ? " set" : "");
    log_line(&l);
}

__attribute__((destructor)) static void nex5n_fini(void)
{
    struct line l;
    l.n = 0;
    if (!log_path)
        return;
    put_s(&l, "[nex5n] exit");
    put_counts(&l);
    log_line(&l);
}

/* ---- the frame ---- */

static void on_frame(void *bmp, uint32_t physv)
{
    unsigned k = __sync_fetch_and_add(&n.frames, 1);
    lock_fn lock = real_lock;
    unlock_fn unlock = real_unlock;
    rowpix_fn rowpix = real_rowpix;
    int fmt = 0, rc = 1, why = -1;
    int16_t *rect = 0, rowpx = 0;
    void *bits = 0;

    if (!lock || !unlock || !rowpix) {
        why = SK_API;
        goto out;
    }
    slot(bmp, SLOT_FORMAT)(bmp, &fmt);
    if (fmt != 1 && fmt != 7) {
        why = SK_FMT;
        goto out;
    }
    slot(bmp, SLOT_RECT)(bmp, &rect);
    rowpix(bmp, &rowpx);
    if (!rect || rect[2] != FRAME_W || rect[3] != FRAME_H || rowpx < FRAME_W || rowpx > 4096) {
        why = SK_SIZE;
        goto out;
    }
    shelf_frame();
    rc = lock(bmp, 0, &bits);        /* try only: -8 busy; never -1 (worker thread) */
    if (rc == -8 && rowpx == FRAME_W && (bits = plane_for(physv)) != 0) {
        /* busy, as it always is on the camera at this call: draw into the plane directly */
        if (nex5n_overlay_draw((uint16_t *)bits, rowpx, FRAME_W, FRAME_H, fmt, &ov) != 0)
            why = SK_DRAW;
        else
            __sync_fetch_and_add(&n.direct, 1);
        if (fmt == 1)
            shown_phys = physv;
        goto out;
    }
    if (rc != 0 || !bits) {
        if (rc == 0)
            unlock(bmp);
        why = SK_LOCK;
        goto out;
    }
    if (nex5n_overlay_draw((uint16_t *)bits, rowpx, FRAME_W, FRAME_H, fmt, &ov) != 0)
        why = SK_DRAW;
    unlock(bmp);

out:
    if (why < 0) {
        unsigned d = __sync_add_and_fetch(&n.drawn, 1);
        if (clear_left)
            clear_left--;
        if (roll_path && !(d % ROLL_RELOAD_FRAMES))
            roll_work(1);
        if (test_keys)
            test_key_next();
        if (arm_path && d >= REARM_FRAMES && __sync_bool_compare_and_swap(&rearmed, 0, 1)) {
            /* healthy: arm the next cold boot again (once per boot, a 1-byte file) */
            int fd = open(arm_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd >= 0) {
                write(fd, "1", 1);
                close(fd);
            }
            if (log_path) {
                struct line l;
                l.n = 0;
                put_kv(&l, "[nex5n] re-armed after frames=", d);
                put_s(&l, fd >= 0 ? "" : " (FAILED to write the arm file)");
                log_line(&l);
            }
        }
    } else {
        __sync_fetch_and_add(&n.skip[why], 1);
    }
    if (log_path && (k < 4 || (!(k & 255) && k < 4096))) {  /* bounded: 4 + 15 lines */
        struct line l;
    l.n = 0;
        put_kv(&l, "[nex5n] frame #", k);
        put_s(&l, why < 0 ? " drawn" : " skip ");
        if (why >= 0)
            put_s(&l, sk_name[why]);
        put_kv(&l, " fmt=", fmt);
        if (rect) {
            put_kv(&l, " rect=", rect[0]);
            put_kv(&l, ",", rect[1]);
            put_kv(&l, ",", rect[2]);
            put_kv(&l, "x", rect[3]);
        }
        put_kv(&l, " rowpx=", rowpx);
        put_kv(&l, " lock=", rc);
        put_s(&l, " phys=");
        put_x(&l, physv);
        put_s(&l, " bits=");
        put_x(&l, (uintptr_t)bits);
        put_counts(&l);
        log_line(&l);
    }
}

EXPORT int GRM_bitmapGetPhysicalAddress(void *bmp, uint32_t *phys)
{
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    getphys_fn real = real_getphys;
    unsigned c = n.calls++;
    int r;

    if (!real) {
        resolve();
        real = real_getphys;
    }
    if (real) {
        r = real(bmp, phys);
    } else {
        /* What the real wrapper does (it asserts on a null bitmap and always returns 0). */
        if (!bmp)
            return -1;
        slot(bmp, SLOT_PHYS)(bmp, phys);
        n.emulated++;
        r = 0;
    }
    if (log_path && c < 8) {     /* the first few call sites, to check the offset on the camera */
        struct line l;
    l.n = 0;
        put_kv(&l, "[nex5n] call #", c);
        put_s(&l, " ra=");
        put_x(&l, ra);
        put_s(&l, " libObj+");
        put_x(&l, ra - obj_base);
        put_s(&l, ra == frame_ra ? " FRAME" : "");
        log_line(&l);
    }
    if (ra == frame_ra && r == 0 && bmp)
        on_frame(bmp, phys ? *phys : 0);
    return r;
}
