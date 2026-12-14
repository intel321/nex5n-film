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
 *   NEX5N_MEM       TEST ONLY: file standing in for /dev/mem (the direct path below)
 *   NEX5N_FRAME_RA  TEST ONLY: hex offset of the frame call's return address in libObj.so
 *                   (default 59edef). The mock libObj in test/ can't put its call site there.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include "overlay.h"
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
static struct nex5n_overlay_state ov = { "PORTRA 400", 0, 36 };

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

static void log_line(struct line *l)
{
    const char *p = log_path;
    int fd;
    if (!p)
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
    if (!obj_base) {
        /* not im.elf: silent, unless logging to stderr (a test from the shell) */
        if (log_path && !(log_path[0] == '-' && !log_path[1]))
            log_path = 0;
    } else if (enabled && (v = getenv("NEX5N_ARM")) && *v) {
        if (access(v, F_OK) == 0 && unlink(v) == 0) {
            armed = " armed";
            arm_path = v;
        } else {
            enabled = 0;
            frame_ra = 0;
            armed = " DISARMED";
        }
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
    rc = lock(bmp, 0, &bits);        /* try only: -8 busy; never -1 (worker thread) */
    if (rc == -8 && rowpx == FRAME_W && (bits = plane_for(physv)) != 0) {
        /* busy, as it always is on the camera at this call: draw into the plane directly */
        if (nex5n_overlay_draw((uint16_t *)bits, rowpx, FRAME_W, FRAME_H, fmt, &ov) != 0)
            why = SK_DRAW;
        else
            __sync_fetch_and_add(&n.direct, 1);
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
