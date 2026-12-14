/* mock_libobj.c: a stand-in libObj.so for testing nex5n_hook.c under qemu.
 *
 * Built as Thumb code (like libObj) into a library named libObj.so, -fPIC with default visibility,
 * so its own calls to its exported GRM_* functions go through its PLT, as in the real one.
 * Behaviour copied from libObj (firmware 1.00, disassembled):
 *   - the exported wrappers call grm::Bitmap virtual slots: +0x10 rect (writes an int16 * to
 *     {x, y, w, h}), +0x1c row pixels (int16), +0x28 format (int), +0x30 physical address,
 *     +0x44 WriteLockBits(timeout, void **bits), +0x48 WriteUnlockBits; slots are offsets from
 *     the vptr, which points 8 bytes into the C++ vtable symbol;
 *   - GetPhysicalAddress, GetRowPixelCount and WriteUnlockBits return 0; WriteLockBits returns 0,
 *     or -8 when the bitmap is locked and the timeout is 0 (the real one waits otherwise);
 *   - the inner descriptor layout: +0x04 x, +0x06 y, +0x08 w, +0x0a h (int16), +0x14 format,
 *     +0x1c row pixels (int16), +0x20 physical address;
 *   - a BitmapFrameBuffer forwards to an inner bitmap, calling the exported
 *     GRM_bitmapGetPhysicalAddress / WriteLockBits / WriteUnlockBits through the PLT (so a hook
 *     on GetPhysicalAddress is re-entered from inside the real call).
 * Two call sites, mock_frame_site and mock_other_site, call GRM_bitmapGetPhysicalAddress through
 * the PLT; the test runner reads the frame site's return offset with objdump. */
#include <stddef.h>
#include <stdint.h>

#define MAXROW 720
#define H 480

struct inner {
    uint32_t r0;
    int16_t x, y, w, h;         /* +0x04 */
    uint32_t r0c, r10;
    int fmt;                    /* +0x14 */
    uint32_t r18;
    int16_t rowpx, r1e;         /* +0x1c */
    uint32_t phys;              /* +0x20 */
    uint32_t r24;
};
_Static_assert(offsetof(struct inner, w) == 8 && offsetof(struct inner, fmt) == 0x14 &&
               offsetof(struct inner, rowpx) == 0x1c && offsetof(struct inner, phys) == 0x20 &&
               sizeof(struct inner) == 0x28, "inner layout");

struct bitmap {                 /* BitmapImpl: vptr, inner, bits (what WriteLockBits returns) */
    void *const *vptr;
    struct inner *in;
    void *bits;
    int writers, readers;
};

struct fbitmap {                /* BitmapFrameBuffer: forwards to the current inner bitmap */
    void *const *vptr;
    struct bitmap *cur;
    struct bitmap *locked;
};

static uint16_t buffer[MAXROW * H];
static struct inner desc = { 0, 0, 0, 640, 480, 0, 0, 1, 0, 640, 0, 0x859bf000, 0 };
static struct bitmap bmp;
static struct fbitmap fbmp;

static struct {
    int phys_calls, locks, lock_fail, unlocks, unlock_err, force_rc, last_timeout, waited;
} st;

typedef void (*slot2)(void *, void *);
typedef int (*lockf)(void *, int, void **);
typedef void (*unlockf)(void *);
#define SLOT(b, off) (*(void *const *)((const char *)((struct bitmap *)(b))->vptr + (off)))

/* ---- the exported GRM functions (the wrappers) ---- */

int GRM_bitmapGetPhysicalAddress(void *b, uint32_t *phys)
{
    st.phys_calls++;
    ((slot2)SLOT(b, 0x30))(b, phys);
    return 0;
}

int GRM_bitmapGetRowPixelCount(void *b, int16_t *rowpx)
{
    ((slot2)SLOT(b, 0x1c))(b, rowpx);
    return 0;
}

int GRM_bitmapWriteLockBits(void *b, int timeout, void **bits)
{
    return ((lockf)SLOT(b, 0x44))(b, timeout, bits);
}

int GRM_bitmapWriteUnlockBits(void *b)
{
    ((unlockf)SLOT(b, 0x48))(b);
    return 0;
}

/* ---- BitmapImpl slots ---- */

static void impl_rect(struct bitmap *b, int16_t **r) { if (r) *r = &b->in->x; }
static void impl_rowpx(struct bitmap *b, int16_t *r) { if (r) *r = b->in->rowpx; }
static void impl_fmt(struct bitmap *b, int *f) { if (f) *f = b->in->fmt; }
static void impl_phys(struct bitmap *b, uint32_t *p) { if (p) *p = b->in->phys; }

static int impl_wlock(struct bitmap *b, int timeout, void **bits)
{
    st.last_timeout = timeout;
    if (st.force_rc) {
        st.lock_fail++;
        return st.force_rc;
    }
    if (b->writers || b->readers) {
        st.lock_fail++;
        if (timeout == 0)
            return -8;
        st.waited++;        /* the real one would wait here (forever for -1) */
        return -11;
    }
    b->writers++;
    st.locks++;
    if (bits)
        *bits = b->bits;
    return 0;
}

static void impl_wunlock(struct bitmap *b)
{
    st.unlocks++;
    if (b->writers <= 0)
        st.unlock_err++;
    else
        b->writers--;
}

static void *const impl_vtable[2 + 0x60 / 4] = {
    0, 0,                                   /* offset-to-top, typeinfo */
    [2 + 0x10 / 4] = (void *)impl_rect,
    [2 + 0x1c / 4] = (void *)impl_rowpx,
    [2 + 0x28 / 4] = (void *)impl_fmt,
    [2 + 0x30 / 4] = (void *)impl_phys,
    [2 + 0x44 / 4] = (void *)impl_wlock,
    [2 + 0x48 / 4] = (void *)impl_wunlock,
};

/* ---- BitmapFrameBuffer slots: unexported getters called directly, exported ones via PLT ---- */

static void fb_rect(struct fbitmap *f, int16_t **r) { ((slot2)SLOT(f->cur, 0x10))(f->cur, r); }
static void fb_rowpx(struct fbitmap *f, int16_t *r) { GRM_bitmapGetRowPixelCount(f->cur, r); }
static void fb_fmt(struct fbitmap *f, int *p) { ((slot2)SLOT(f->cur, 0x28))(f->cur, p); }
static void fb_phys(struct fbitmap *f, uint32_t *p) { GRM_bitmapGetPhysicalAddress(f->cur, p); }

static int fb_wlock(struct fbitmap *f, int timeout, void **bits)
{
    int rc = GRM_bitmapWriteLockBits(f->cur, timeout, bits);
    if (rc == 0)
        f->locked = f->cur;
    return rc;
}

static void fb_wunlock(struct fbitmap *f)
{
    if (f->locked) {
        struct bitmap *b = f->locked;
        f->locked = 0;
        GRM_bitmapWriteUnlockBits(b);
    }
}

static void *const fb_vtable[2 + 0x60 / 4] = {
    0, 0,
    [2 + 0x10 / 4] = (void *)fb_rect,
    [2 + 0x1c / 4] = (void *)fb_rowpx,
    [2 + 0x28 / 4] = (void *)fb_fmt,
    [2 + 0x30 / 4] = (void *)fb_phys,
    [2 + 0x44 / 4] = (void *)fb_wlock,
    [2 + 0x48 / 4] = (void *)fb_wunlock,
};

/* ---- the two call sites (through the PLT) ---- */

__attribute__((noinline)) uint32_t mock_frame_site(void *b)
{
    uint32_t phys = 0;
    if (GRM_bitmapGetPhysicalAddress(b, &phys) != 0)
        return 1;
    return phys;
}

__attribute__((noinline)) uint32_t mock_other_site(void *b)
{
    uint32_t phys = 0;
    if (GRM_bitmapGetPhysicalAddress(b, &phys) != 0)
        return 2;           /* differs from the frame site, so the two are never folded */
    return phys;
}

/* ---- test control ---- */

/* kind 0: BitmapImpl, 1: BitmapFrameBuffer around it. Resets the state and the counters. */
void *mock_setup(int kind, int w, int h, int fmt, int rowpx, uint16_t fill)
{
    int i;
    desc.w = w;
    desc.h = h;
    desc.fmt = fmt;
    desc.rowpx = rowpx;
    for (i = 0; i < MAXROW * H; i++)
        buffer[i] = fill;
    bmp.vptr = impl_vtable + 2;
    bmp.in = &desc;
    bmp.bits = buffer;
    bmp.writers = bmp.readers = 0;
    fbmp.vptr = fb_vtable + 2;
    fbmp.cur = &bmp;
    fbmp.locked = 0;
    st.phys_calls = st.locks = st.lock_fail = st.unlocks = st.unlock_err = 0;
    st.force_rc = 0;
    st.last_timeout = 12345;
    st.waited = 0;
    return kind ? (void *)&fbmp : (void *)&bmp;
}

void mock_force_lock_rc(int rc) { st.force_rc = rc; }
void mock_hold_lock(int on) { bmp.writers = on ? 1 : 0; }   /* someone else holds the lock */
uint16_t *mock_buffer(void) { return buffer; }

/* out: phys_calls, locks, lock_fail, unlocks, unlock_err, last_timeout, waited, writers */
void mock_stats(int out[8])
{
    out[0] = st.phys_calls;
    out[1] = st.locks;
    out[2] = st.lock_fail;
    out[3] = st.unlocks;
    out[4] = st.unlock_err;
    out[5] = st.last_timeout;
    out[6] = st.waited;
    out[7] = bmp.writers;
}

/* ---- the photo-written callback (really libmpr's MprMonCtrl::ConPutWriteStill, called through
 * libmpr's PLT; here through this library's PLT, which the hook interposes the same way).
 * Cb_WriteStill: word 0 the error, word 8 the written file's path. ---- */
static int done_calls;

long _ZNK10MprMonCtrl16ConPutWriteStillEPN5MprIf13Cb_WriteStillE(long self, long cb)
{
    done_calls++;
    return self == 0x5000 && ((long *)cb)[3] == 0x10064 ? 0x3333 : 0x4444;
}

long mock_photo_done(const char *path, int err)
{
    long cb[9] = { err, 0, 0, 0x10064, 0, 0, 0, 0, (long)path };
    return _ZNK10MprMonCtrl16ConPutWriteStillEPN5MprIf13Cb_WriteStillE(0x5000, (long)cb);
}

int mock_photo_calls(void) { return done_calls; }

/* ---- keys: AbstractUtilityManager::pushEvent(Event *), as InputService calls it (through the
 * PLT); the Event's id at +4. Forwarded events are recorded in order and freed, as the app's
 * queue would; Event::~Event and operator delete count what the hook drops. ---- */
#include <stdlib.h>
static unsigned fwd[64];
static int nfwd, ndtor, ndel, bad_self;

void _ZN22AbstractUtilityManager9pushEventEP5Event(void *self, void *ev)
{
    if (self != (void *)0x6000)
        bad_self++;
    if (((unsigned *)ev)[1] == 0x11004003 && ((unsigned char *)ev)[9] != 1)
        bad_self++;                             /* a model request must wake the main loop */
    if (nfwd < 64)
        fwd[nfwd++] = ((unsigned *)ev)[1];
    free(ev);
}

void _ZN5EventD1Ev(void *ev) { ndtor++; ((unsigned *)ev)[1] = 0xdead; }
void _ZdlPv(void *p) { ndel++; free(p); }

void mock_key(unsigned id)
{
    unsigned *ev = malloc(16);
    ev[0] = 0; ev[1] = id; ev[2] = 0x104; ev[3] = 0;
    _ZN22AbstractUtilityManager9pushEventEP5Event((void *)0x6000, ev);
}

/* "id id ...|dropped=N" into buf */
void mock_key_report(char *buf, int cap)
{
    static const char hx[] = "0123456789abcdef";
    int i, k, n = 0;
    for (i = 0; i < nfwd && n < cap - 12; i++) {
        for (k = 28; k >= 0; k -= 4)
            buf[n++] = hx[(fwd[i] >> k) & 15];
        buf[n++] = ' ';
    }
    buf[n] = 0;
    if (ndtor != ndel || bad_self)
        buf[0] = '!';                           /* a mismatch: the test fails */
}
int mock_key_dropped(void) { return ndel; }

/* ---- model requests: what Sony's menus build (setprobe/README.md), here only recorded.
 * ParamList (8 bytes): [0] -> 16 ParamBase pointers, [1] = count. PrmNumber: +4 type 1,
 * +8 key, +0xc value. createRequestModelExecuteEvent returns an Event 0x11004003 and records
 * "cmd=0x3f 1ed=17 ; " for each request; byte +9 must be 1 when it's pushed. ---- */
#include <stdio.h>
#include <string.h>
static char reqs[1024];
static int nreq_bad;

void *_Znwj(unsigned n) { return calloc(1, n); }
void *_ZN9ParamListC1Ev(void *l) { ((void **)l)[0] = calloc(16, sizeof(void *)); ((int *)l)[1] = 0; return l; }
void *_ZN9PrmNumberC1Ei(void *p, int v) { ((int *)p)[1] = 1; ((int *)p)[3] = v; return p; }
int _ZN9ParamList3addEmP9ParamBase(void *l, unsigned long key, void *p)
{
    int *n = &((int *)l)[1];
    ((unsigned long *)p)[2] = key;
    if (*n < 16)
        ((void **)((void **)l)[0])[(*n)++] = p;
    return 0;
}
void *_ZN22AbstractUtilityManager30createRequestModelExecuteEventEimP9ParamList(void *self, int model,
                                                                               unsigned long cmd, void *l)
{
    unsigned *ev = calloc(1, 16);
    int i, len = (int)strlen(reqs);
    (void)self;
    if (model != 0xb || (cmd & 0xfffff000u) != 0x1200b000u)
        nreq_bad++;
    len += snprintf(reqs + len, sizeof reqs - len, "cmd=0x%lx", cmd & 0xfff);
    for (i = 0; i < ((int *)l)[1]; i++) {
        int *p = ((int **)((void **)l)[0])[i];
        len += snprintf(reqs + len, sizeof reqs - len, " %x=%d", p[2], p[3]);
    }
    snprintf(reqs + len, sizeof reqs - len, " ; ");
    ev[1] = 0x11004003;
    return ev;
}
void mock_requests(char *buf, int cap) { snprintf(buf, cap, "%s%s", nreq_bad ? "! " : "", reqs); }
