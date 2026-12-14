/* nex5n_probe.c: LD_PRELOAD probe for the NEX-5N camera program im.elf (firmware 1.00).
 *
 * Question it answers on the camera: which function runs exactly once per still photo? The owner
 * takes a known number of photos; the log shows which candidate fired that many times. The probe
 * only counts and logs. Every wrapper calls the real function with the same arguments and returns
 * its result unchanged.
 *
 * Candidates (research/hook/probe/README.md has the evidence). All are exported by libmpr.so
 * (Sony's media library, which writes the files) and reached through a PLT, so a preloaded
 * definition wins:
 *   WriteStill      MprIf::WriteStill(WriteStillParam *, StillInfo *, ulong n)      libObj -> libmpr
 *                   one call site, libObj 0x716904 (ra libObj+0x716909), in MprAcsr::WriteStill,
 *                   reached from ObjStillRecorder::RecordStill and ObjStillRecorder::WriteStill
 *   WriteStillDone  MprMonCtrl::ConPutWriteStill(Cb_WriteStill *) const              libmpr -> libmpr
 *                   the write's completion (FeaCore's WriteStill callback, ra libmpr+0x40ff3f);
 *                   Cb_WriteStill +0x20 is the access path of the written file
 *   LogWriteStill   MprIfLog::WriteStill(WriteStillParam *) (static)                 libmpr -> libmpr
 *                   called by both MprIf::WriteStill overloads (ra libmpr+0x179bfb / +0x179bdd)
 *   FlushWriteStill MprIf::FlushWriteStill(FlushWriteStillParam *)                  libObj -> libmpr
 *   EncodeStill     MprIf::EncodeStill(EncodeStillParam *)                          libObj -> libmpr
 *   SetRemain       MprIf::SetRemainCaptureCount(ulong, ulong)                      libObj -> libmpr
 *   ReserveNumbers  MprIf::ReserveEntryNumbers(ulong, ulong, EntryNumber *)         libObj -> libmpr
 *   SetExifInfo     MprIf::SetExifInfo(bool, BufferArea *)                          libObj -> libmpr
 * The C++ members take `this` first (r0); they are defined here under their mangled names.
 *
 * Rules: no malloc, no locks, never waits; the log line is built on the stack and written with
 * open/write/close (bounded: the first NEX5N_PROBE_MAX calls of each candidate, then every 10th).
 * Counters are atomic (ARMv6K ldrex/strex). Timestamps and thread ids come from raw Linux
 * syscalls (clock_gettime(CLOCK_MONOTONIC), gettid), so libsonyc's NetBSD-style ABI doesn't matter.
 *
 * Environment, read once at load:
 *   NEX5N_PROBE_LOG  file to append to ("-" = stderr); default NEX5N_LOG; unset = silent
 *   NEX5N_PROBE_MAX  lines per candidate before thinning to every 10th call (default 50)
 *   NEX5N_PROBE_OFF  set: forward only, log nothing (counting still happens)
 * Outside im.elf (no libmpr.so in the process) it resolves nothing and stays silent, unless the
 * log is "-" (a test from the shell).
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>
#include "sonylibc.h"

#define EXPORT __attribute__((visibility("default")))

enum { C_WRITE, C_DONE, C_LOGW, C_FLUSH, C_ENCODE, C_REMAIN, C_RESERVE, C_EXIF, C_N };

static const struct {
    const char *sym, *name, *tag;
    uint32_t site;      /* expected return address on the camera, as lib + offset (Thumb | 1) */
    char in_mpr;        /* 1: the expected caller is libmpr.so, 0: libObj.so */
} cand[C_N] = {
    { "_ZN5MprIf10WriteStillEPNS_15WriteStillParamEPN3MPR9StillInfoEm", "WriteStill", "W", 0x716909, 0 },
    { "_ZNK10MprMonCtrl16ConPutWriteStillEPN5MprIf13Cb_WriteStillE", "WriteStillDone", "D", 0x40ff3f, 1 },
    { "_ZN8MprIfLog10WriteStillEPN5MprIf15WriteStillParamE", "LogWriteStill", "L", 0x179bfb, 1 },
    { "_ZN5MprIf15FlushWriteStillEPNS_20FlushWriteStillParamE", "FlushWriteStill", "F", 0x716a55, 0 },
    { "_ZN5MprIf11EncodeStillEPNS_16EncodeStillParamE", "EncodeStill", "E", 0x717b75, 0 },
    { "_ZN5MprIf21SetRemainCaptureCountEmm", "SetRemain", "R", 0x719389, 0 },
    { "_ZN5MprIf19ReserveEntryNumbersEmmPN3MPR11EntryNumberE", "ReserveNumbers", "N", 0x63a86f, 0 },
    { "_ZN5MprIf11SetExifInfoEbPN3MPR10BufferAreaE", "SetExifInfo", "X", 0x7164e3, 0 },
};

typedef long (*fn1)(long);
typedef long (*fn2)(long, long);
typedef long (*fn3)(long, long, long);
typedef long (*fn4)(long, long, long, long);

static void *volatile real[C_N];
static volatile unsigned count[C_N];
#define NRA 6
static volatile uintptr_t ra_tab[C_N][NRA];
static volatile unsigned ra_cnt[C_N][NRA];
static volatile unsigned ra_lost[C_N];

static uintptr_t obj_base, mpr_base;    /* libObj.so / libmpr.so load bases, 0 = unknown */
static const char *log_path;
static unsigned log_max = 50;
static int quiet;
static const char *volatile last_path;  /* WriteStillParam.pRetAccessPath of the last WriteStill */

/* ---- raw syscalls (ARM EABI): no libc ABI questions ---- */

static long sys2(long nr, long a, long b)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r7 __asm__("r7") = nr;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r7) : "memory");
    return r0;
}
#define NR_GETTID 224
#define NR_CLOCK_GETTIME 263
#define CLOCK_MONO 1

/* ---- log line: no stdio, no malloc ---- */

struct line { int n; char b[320]; };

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

static void put_u(struct line *l, uint32_t u, int width)
{
    char t[12];
    int i = 11;
    t[i] = 0;
    do t[--i] = '0' + u % 10; while (((u /= 10) || 11 - i < width) && i > 0);
    put_s(l, t + i);
}

static void put_d(struct line *l, long v)
{
    if (v < 0) {
        put_s(l, "-");
        put_u(l, -(uint32_t)v, 1);
    } else {
        put_u(l, (uint32_t)v, 1);
    }
}

static void put_kd(struct line *l, const char *k, long v) { put_s(l, k); put_d(l, v); }
static void put_kx(struct line *l, const char *k, uint32_t v) { put_s(l, k); put_x(l, v); }

static void log_line(struct line *l)
{
    const char *p = log_path;
    int fd;
    if (!p || quiet)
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

static const char *base_name(const char *s)
{
    const char *b = s;
    for (; s && *s; s++)
        if (*s == '/')
            b = s + 1;
    return b;
}

/* "libObj.so+0x716909" for the two libraries we know (the nearest base below, within 16 MB);
 * dladdr for anything else (only on logged lines) */
static void put_where(struct line *l, uintptr_t a)
{
    uintptr_t b = 0;
    const char *n = 0;
    if (obj_base && a >= obj_base && a - obj_base < 0x1000000)
        b = obj_base, n = "libObj.so";
    if (mpr_base && a >= mpr_base && a - mpr_base < 0x1000000 && (!n || mpr_base > b))
        b = mpr_base, n = "libmpr.so";
    if (!n) {
        Dl_info i;
        if (dladdr((void *)a, &i) && i.dli_fname) {
            b = (uintptr_t)i.dli_fbase;
            n = base_name(i.dli_fname);
        }
    }
    if (n) {
        put_s(l, n);
        put_s(l, "+");
        put_x(l, a - b);
    } else {
        put_x(l, a);
    }
}

/* Copy a C string (or UTF-16LE) of printable ASCII from p, at most max bytes. */
static int copy_path(char *dst, int cap, const char *p, int max)
{
    int n = 0, i, step;
    if (!p)
        return 0;
    step = (p[0] && !p[1] && p[2]) ? 2 : 1;     /* "B\0:\0..." */
    for (i = 0; i < max && n < cap - 1; i += step) {
        char c = p[i];
        if (c < ' ' || c > '~')
            break;
        dst[n++] = c;
    }
    dst[n] = 0;
    return n;
}

/* "...\DCIM\100MSDCF\DSC01234.JPG" -> file number 1234 and folder 100 (-1 if absent) */
static void put_fileno(struct line *l, const char *s, int n)
{
    int dot = -1, i, j, v = 0, dir = -1;
    for (i = 0; i < n; i++)
        if (s[i] == '.')
            dot = i;
        else if (i >= 3 && s[i] == 'M' && i + 4 < n && s[i + 1] == 'S' && s[i + 2] == 'D' && s[i + 3] == 'C'
                 && s[i + 4] == 'F' && s[i - 1] >= '0' && s[i - 1] <= '9' && s[i - 2] >= '0' && s[i - 2] <= '9'
                 && s[i - 3] >= '0' && s[i - 3] <= '9')
            dir = (s[i - 3] - '0') * 100 + (s[i - 2] - '0') * 10 + (s[i - 1] - '0');
    if (dot < 1)
        return;
    for (j = dot; j > 0 && dot - j < 9 && s[j - 1] >= '0' && s[j - 1] <= '9'; j--)
        ;
    if (j == dot)
        return;
    for (i = j; i < dot; i++)
        v = v * 10 + (s[i] - '0');
    put_kd(l, " fileno=", v);
    if (dir >= 0)
        put_kd(l, " dir=", dir);
    put_s(l, " ext=");
    put_s(l, s + dot + 1);
}

static void put_ms(struct line *l)
{
    long ts[2] = { 0, 0 };
    sys2(NR_CLOCK_GETTIME, CLOCK_MONO, (long)ts);
    put_u(l, (uint32_t)ts[0], 1);
    put_s(l, ".");
    put_u(l, (uint32_t)ts[1] / 1000000u, 3);
}

/* ---- counting ---- */

static unsigned ra_note(int c, uintptr_t ra)
{
    int i;
    for (i = 0; i < NRA; i++) {
        uintptr_t v = ra_tab[c][i];
        if (v == ra || (v == 0 && (__sync_bool_compare_and_swap(&ra_tab[c][i], 0, ra) || ra_tab[c][i] == ra)))
            return __sync_add_and_fetch(&ra_cnt[c][i], 1);
    }
    __sync_fetch_and_add(&ra_lost[c], 1);
    return 0;
}

/* Starts a line if this call is to be logged: "[shot] W#3 WriteStill ra=libObj.so+0x716909*
 * t=123.456 tid=412 (3 at this ra)". Returns 0 if not logged. */
static int will_log(unsigned k)
{
    return log_path && !quiet && (k < log_max || (k % 10 == 0 && k < 100000));
}

static int begin(struct line *l, int c, unsigned k, uintptr_t ra, unsigned at_ra)
{
    if (!will_log(k))
        return 0;
    l->n = 0;
    put_s(l, "[shot] ");
    put_s(l, cand[c].tag);
    put_s(l, "#");
    put_u(l, k + 1, 1);
    put_s(l, " ");
    put_s(l, cand[c].name);
    put_s(l, " ra=");
    put_where(l, ra);
    if (ra - (cand[c].in_mpr ? mpr_base : obj_base) == cand[c].site && (cand[c].in_mpr ? mpr_base : obj_base))
        put_s(l, "*");      /* the call site the probe expects on the camera */
    put_s(l, " t=");
    put_ms(l);
    put_kd(l, " tid=", sys2(NR_GETTID, 0, 0));
    put_kd(l, " at_ra=", at_ra);
    return 1;
}

static void finish(struct line *l)
{
    int i;
    put_s(l, " |");
    for (i = 0; i < C_N; i++) {
        put_s(l, " ");
        put_s(l, cand[i].tag);
        put_s(l, "=");
        put_u(l, count[i], 1);
    }
    log_line(l);
}

/* ---- set-up ---- */

static uintptr_t base_of(void *p)
{
    Dl_info i;
    return (p && dladdr(p, &i)) ? (uintptr_t)i.dli_fbase : 0;
}

static void resolve(void)
{
    int i;
    for (i = 0; i < C_N; i++)
        if (!real[i])
            real[i] = dlsym(RTLD_NEXT, cand[i].sym);
    if (!mpr_base)
        mpr_base = base_of(real[C_WRITE]);
    if (!obj_base)          /* exported by libObj.so only */
        obj_base = base_of(dlsym(RTLD_DEFAULT, "ObjStillRecorder_Init"));
}

static void *get(int c)
{
    if (!real[c])
        resolve();
    return real[c];
}

__attribute__((constructor)) static void probe_init(void)
{
    const char *v;
    struct line l;
    int i;

    log_path = getenv("NEX5N_PROBE_LOG");
    if (!log_path || !*log_path)
        log_path = getenv("NEX5N_LOG");
    if (log_path && !*log_path)
        log_path = 0;
    if ((v = getenv("NEX5N_PROBE_MAX")) && *v) {
        log_max = 0;
        for (; *v >= '0' && *v <= '9'; v++)
            log_max = log_max * 10 + (*v - '0');
    }
    quiet = getenv("NEX5N_PROBE_OFF") != 0;
    resolve();
    if (!real[C_WRITE] && log_path && !(log_path[0] == '-' && !log_path[1]))
        log_path = 0;       /* not im.elf: silent */
    if (!log_path || quiet)
        return;
    l.n = 0;
    put_kd(&l, "[shot] load pid=", getpid());
    put_kx(&l, " libObj=", obj_base);
    put_kx(&l, " libmpr=", mpr_base);
    put_kd(&l, " max=", log_max);
    log_line(&l);
    for (i = 0; i < C_N; i++) {
        l.n = 0;
        put_s(&l, "[shot] real ");
        put_s(&l, cand[i].tag);
        put_s(&l, " ");
        put_s(&l, cand[i].name);
        put_s(&l, " = ");
        if (real[i])
            put_where(&l, (uintptr_t)real[i]);
        else
            put_s(&l, "NOT FOUND");
        put_s(&l, " expect ra ");
        put_s(&l, cand[i].in_mpr ? "libmpr.so+" : "libObj.so+");
        put_x(&l, cand[i].site);
        log_line(&l);
    }
}

__attribute__((destructor)) static void probe_fini(void)
{
    struct line l;
    int c, i;
    if (!log_path || quiet)
        return;
    for (c = 0; c < C_N; c++) {
        l.n = 0;
        put_s(&l, "[shot] total ");
        put_s(&l, cand[c].name);
        put_kd(&l, " = ", count[c]);
        for (i = 0; i < NRA && ra_tab[c][i]; i++) {
            put_s(&l, ", ");
            put_where(&l, ra_tab[c][i]);
            put_kd(&l, ": ", ra_cnt[c][i]);
        }
        if (ra_lost[c])
            put_kd(&l, ", other: ", ra_lost[c]);
        log_line(&l);
    }
}

/* ---- the wrappers ---- */

#define ENTER(c)                                                    \
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);          \
    unsigned k = __sync_fetch_and_add(&count[c], 1);                \
    unsigned at_ra = ra_note(c, ra);                                \
    struct line l

static long missing(int c)
{
    struct line l;
    l.n = 0;
    put_s(&l, "[shot] MISSING real ");
    put_s(&l, cand[c].name);
    log_line(&l);
    return -1;
}

/* WriteStillParam (0x40 bytes, from MprIfLog::WriteStill and FeaCore::WriteStill in libmpr):
 *   +0x00 captureDate (T_LTM: +2 year u16, +4 month, +5 day, +6 hour, +7 min, +8 sec)
 *   +0x0c category  +0x10 burstCount  +0x14 totalBurstCount  +0x18 mmgrId  +0x1c filepath
 *   +0x20 imageWidth  +0x24 imageHeight  +0x28 bWriteMain  +0x29 bWriteVGA  +0x2a bWriteThumbnail
 *   +0x2c pRetAccessPath  +0x30 retAccessPathMaxSize  +0x34 originalDate */
EXPORT long _ZN5MprIf10WriteStillEPNS_15WriteStillParamEPN3MPR9StillInfoEm(long self, long param, long info, long n)
{
    ENTER(C_WRITE);
    fn4 f = (fn4)get(C_WRITE);
    const unsigned char *p = (const unsigned char *)param;
    const char *prev = last_path;
    char path[104];
    int plen = 0;
    long r;

    /* the previous write has finished (MprAcsr waits for each one), and libmpr reuses the same
     * buffer: read the previous file's name before the real call queues the next write */
    if (prev && will_log(k))
        plen = copy_path(path, sizeof path, prev, 101);
    if (p)
        last_path = *(const char *const *)(p + 0x2c);
    r = f ? f(self, param, info, n) : missing(C_WRITE);
    if (!begin(&l, C_WRITE, k, ra, at_ra))
        return r;
    put_kd(&l, " rc=", r);
    put_kd(&l, " n=", n);
    if (p) {
        put_s(&l, " date=");
        put_u(&l, *(const uint16_t *)(p + 2), 4);
        put_s(&l, "-");
        put_u(&l, p[4], 2);
        put_s(&l, "-");
        put_u(&l, p[5], 2);
        put_s(&l, "T");
        put_u(&l, p[6], 2);
        put_s(&l, ":");
        put_u(&l, p[7], 2);
        put_s(&l, ":");
        put_u(&l, p[8], 2);
        put_kd(&l, " cat=", *(const int32_t *)(p + 0x0c));
        put_kd(&l, " burst=", *(const int32_t *)(p + 0x10));
        put_kd(&l, "/", *(const int32_t *)(p + 0x14));
        put_kx(&l, " mmgr=", *(const uint32_t *)(p + 0x18));
        put_kx(&l, " retpath=", *(const uint32_t *)(p + 0x2c));
        put_kd(&l, " max=", *(const int32_t *)(p + 0x30));
    }
    if (plen > 0) {
        put_s(&l, " prev=");
        put_s(&l, path);
        put_fileno(&l, path, plen);
    }
    finish(&l);
    return r;
}

/* Cb_WriteStill (FeaCore's WriteStill callback, libmpr 0x40fe50): +0 errCd, +4 result,
 * +0xc EntryId, +0x1c flag, +0x20 char *access path of the written file */
EXPORT long _ZNK10MprMonCtrl16ConPutWriteStillEPN5MprIf13Cb_WriteStillE(long self, long cb)
{
    ENTER(C_DONE);
    fn2 f = (fn2)get(C_DONE);
    const uint32_t *w = (const uint32_t *)cb;
    char path[104];
    int plen = 0;
    long r;

    if (w && will_log(k))
        plen = copy_path(path, sizeof path, (const char *)w[8], 101);
    r = f ? f(self, cb) : missing(C_DONE);
    if (!begin(&l, C_DONE, k, ra, at_ra))
        return r;
    if (w) {
        put_kx(&l, " err=", w[0]);
        put_kx(&l, " res=", w[1]);
        put_kx(&l, " entry=", w[3]);
        put_kx(&l, ",", w[4]);
        put_kx(&l, " pathp=", w[8]);
        if (w[8] && (const char *)w[8] == last_path)
            put_s(&l, "(=retpath)");
        if (plen > 0) {
            put_s(&l, " path=");
            put_s(&l, path);
            put_fileno(&l, path, plen);
        }
    }
    finish(&l);
    return r;
}

EXPORT long _ZN8MprIfLog10WriteStillEPN5MprIf15WriteStillParamE(long param)
{
    ENTER(C_LOGW);
    fn1 f = (fn1)get(C_LOGW);
    long r = f ? f(param) : missing(C_LOGW);
    if (begin(&l, C_LOGW, k, ra, at_ra)) {
        if (param)
            put_kx(&l, " mmgr=", *(const uint32_t *)(param + 0x18));
        finish(&l);
    }
    return r;
}

EXPORT long _ZN5MprIf15FlushWriteStillEPNS_20FlushWriteStillParamE(long self, long param)
{
    ENTER(C_FLUSH);
    fn2 f = (fn2)get(C_FLUSH);
    long r = f ? f(self, param) : missing(C_FLUSH);
    if (begin(&l, C_FLUSH, k, ra, at_ra)) {
        put_kd(&l, " rc=", r);
        if (param) {
            put_kx(&l, " p0=", ((const uint32_t *)param)[0]);
            put_kx(&l, " p1=", ((const uint32_t *)param)[1]);
        }
        finish(&l);
    }
    return r;
}

EXPORT long _ZN5MprIf11EncodeStillEPNS_16EncodeStillParamE(long self, long param)
{
    ENTER(C_ENCODE);
    fn2 f = (fn2)get(C_ENCODE);
    long r = f ? f(self, param) : missing(C_ENCODE);
    if (begin(&l, C_ENCODE, k, ra, at_ra)) {
        put_kd(&l, " rc=", r);
        finish(&l);
    }
    return r;
}

EXPORT long _ZN5MprIf21SetRemainCaptureCountEmm(long self, long a, long b)
{
    ENTER(C_REMAIN);
    fn3 f = (fn3)get(C_REMAIN);
    long r = f ? f(self, a, b) : missing(C_REMAIN);
    if (begin(&l, C_REMAIN, k, ra, at_ra)) {
        put_kx(&l, " mmgr=", a);
        put_kd(&l, " count=", b);
        put_kd(&l, " rc=", r);
        finish(&l);
    }
    return r;
}

EXPORT long _ZN5MprIf19ReserveEntryNumbersEmmPN3MPR11EntryNumberE(long self, long a, long b, long out)
{
    ENTER(C_RESERVE);
    fn4 f = (fn4)get(C_RESERVE);
    long r = f ? f(self, a, b, out) : missing(C_RESERVE);
    if (begin(&l, C_RESERVE, k, ra, at_ra)) {
        put_kx(&l, " mmgr=", a);
        put_kd(&l, " n=", b);
        put_kx(&l, " out=", out);
        put_kd(&l, " rc=", r);
        finish(&l);
    }
    return r;
}

EXPORT long _ZN5MprIf11SetExifInfoEbPN3MPR10BufferAreaE(long self, long on, long area)
{
    ENTER(C_EXIF);
    fn3 f = (fn3)get(C_EXIF);
    long r = f ? f(self, on, area) : missing(C_EXIF);
    if (begin(&l, C_EXIF, k, ra, at_ra)) {
        put_kd(&l, " on=", on & 0xff);
        put_kx(&l, " area=", area);
        put_kd(&l, " rc=", r);
        finish(&l);
    }
    return r;
}
