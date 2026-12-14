/* setprobe.c: LD_PRELOAD probe for the NEX-5N camera program im.elf (firmware 1.00).
 *
 * Question it answers on the camera: how does Sony's menu set ISO, white balance (colour
 * temperature) and Creative Style, with which numbers, on which thread, through which queue? The
 * owner changes those settings in Sony's menus; the log shows each candidate's calls with their
 * parameters decoded. The probe only logs. Every wrapper calls the real function with the same
 * arguments and returns its result unchanged.
 *
 * The path, found offline (README.md has the evidence):
 *   menu view (viewUnified2.so: CAMERA_ISO_GAIN, CAMERA_WB, CAMERA_CREATIVE_STYLE)
 *     -> ViewBase::requestModelExecute(view, "model/CAMERA", cmd, ParamList *)          [R]
 *          ISO cmd 0x3f {0x1ed: code}; WB cmd 0x12 {0x136: mode, 0x139, 0x13c, 0x13f: K/100};
 *          Creative Style cmd 0x26 {0x17f: style, 0x182, 0x185, 0x188}
 *     -> AbstractUtilityManager::createRequestModelExecuteEvent(this, model 0xb,
 *          0x12000000 + 0xb000 + cmd, list): Event 0x11004003, dest 2, params 7 = model, 8 = cmd  [E]
 *     -> View::requestApplicationExecute(view, ev): adds param 6 = the view's id           [A]
 *     -> EventManager::push(app queue, ev)  (the main loop's queue; g_pEvtMgr)              [Q]
 *     -> main thread: ModelManager -> model/CAMERA handles Event(0x1200b0xx)
 *   G  ViewBase::getModelInfo(view, model, info, out, in): how the menus read current values
 *   W  BackupManager::Bkup_Write(id, data)  B  BackupManager::Bkup_Read(id, data)  (libObj)
 *   K  Backup_write(mode, id, data)  (libbackup.so): every backup write, the model's too
 * All are exported and called through PLTs (libObj's own calls too: R_ARM_JUMP_SLOT each, no
 * DT_SYMBOLIC), so a preloaded definition wins. C++ members take `this` first (r0); W and B are
 * static members (no `this`).
 *
 * Layouts (libObj, read 2026-12-13): Event (0x10): +0 int *refcount, +4 id, +8 u8 dest,
 * +9 u8 queue (1 = the cross-thread queue, wakes the main loop; 0 = the same-thread queue),
 * +0xc ParamList *. ParamList: +0 -> vector {begin, end, cap} of ParamBase *. ParamBase: +0 vptr,
 * +4 type, +8 key; PrmNumber is type 1, value at +0xc. View: +0x18 view id, +0x24 -> +0x10 its
 * EventManager.
 *
 * Rules: no malloc, no locks, never waits. A line is built on the stack and written with
 * open/append/close. At most NEX5N_PROBE_MAX lines per process (default and ceiling 2000: the
 * camera's /tmp is flash), a line budget per candidate, and a small table per candidate that
 * logs the first calls about each thing (a model + command, a backup id...) and then only when
 * its values change, a few times at most: idle polling can't fill the log. Calls that aren't
 * logged cost a few atomic operations. Timestamps and thread ids come from raw syscalls.
 *
 * Environment, read once (at load, or at the first wrapped call if that comes first):
 *   NEX5N_PROBE_LOG  file to append to ("-" = stderr); default NEX5N_LOG; unset = silent
 *   NEX5N_PROBE_MAX  most lines this process writes (default 2000, never more)
 *   NEX5N_PROBE_OFF  set: forward only, log nothing
 * Outside im.elf (no libObj.so in the process) it resolves nothing and stays silent, unless the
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
#define LOG_CEILING 2000

enum { R_REQ, E_MKEV, A_APPEX, Q_QUEUE, G_INFO, W_BKW, B_BKR, K_BACKUP, N_C };

static const struct {
    const char *sym, *tag, *name;
    uint32_t site;      /* expected return address in libObj (offset | 1), 0 = many sites */
    uint16_t budget;    /* most lines this candidate may write */
} cand[N_C] = {
    { "_ZN8ViewBase19requestModelExecuteEPKcmP9ParamList", "R", "requestModelExecute", 0, 400 },
    { "_ZN22AbstractUtilityManager30createRequestModelExecuteEventEimP9ParamList", "E",
      "createRequestModelExecuteEvent", 0x5244f1, 300 },
    { "_ZN4View25requestApplicationExecuteEP5Event", "A", "requestApplicationExecute", 0x524513, 120 },
    { "_ZN12EventManager4pushEP5Event", "Q", "EventManager::push", 0, 250 },
    { "_ZN8ViewBase12getModelInfoEPKciP9ParamListPKS2_", "G", "getModelInfo", 0, 300 },
    { "_ZN13BackupManager10Bkup_WriteEiPKv", "W", "Bkup_Write", 0, 200 },
    { "_ZN13BackupManager9Bkup_ReadEiPv", "B", "Bkup_Read", 0, 150 },
    { "Backup_write", "K", "Backup_write", 0, 200 },
};

#define EV_MODEL_EXEC 0x11004003u   /* request model execute (createRequestModelExecuteEvent) */
#define EV_MODEL_BOUNCE 0x11004004u /* ModelManager: model missing or busy, request handed back */

typedef long (*fn2)(long, long);
typedef long (*fn3)(long, long, long);
typedef long (*fn4)(long, long, long, long);
typedef long (*fn5)(long, long, long, long, long);

static void *volatile real[N_C];
static volatile unsigned count[N_C], logged[N_C], dropped[N_C];

static uintptr_t obj_base;          /* libObj.so's load base, 0 = unknown */
static void *const volatile *g_evtmgr;  /* &g_pEvtMgr in libObj (data), 0 = unknown */
static const char *log_path;
static unsigned log_max = LOG_CEILING;
static volatile unsigned lines;
static int quiet;
static volatile int state;          /* 0 not set up, 1 setting up, 2 ready */

/* ---- raw syscalls (ARM EABI) ---- */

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

struct line { int n; char b[360]; };

static void put_s(struct line *l, const char *s)
{
    while (s && *s && l->n < (int)sizeof l->b - 2)
        l->b[l->n++] = *s++;
}

static void put_hex(struct line *l, uint32_t v, int prefix)
{
    char t[11];
    int i = 10;
    t[i] = 0;
    do t[--i] = "0123456789abcdef"[v & 15]; while ((v >>= 4) && i > 2);
    if (prefix) {
        t[--i] = 'x';
        t[--i] = '0';
    }
    put_s(l, t + i);
}
#define put_x(l, v) put_hex(l, v, 1)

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

/* a setting's value: small negatives in decimal (shifts, -1 sharpness), the rest in hex */
static void put_val(struct line *l, uint32_t v)
{
    if ((int32_t)v < 0 && (int32_t)v > -100000)
        put_d(l, (int32_t)v);
    else
        put_x(l, v);
}

static void put_kd(struct line *l, const char *k, long v) { put_s(l, k); put_d(l, v); }
static void put_kx(struct line *l, const char *k, uint32_t v) { put_s(l, k); put_x(l, v); }

/* a C string from the program (model names): printable ASCII, at most max bytes */
static void put_str(struct line *l, const char *p, int max)
{
    int i;
    if (!p) {
        put_s(l, "(null)");
        return;
    }
    for (i = 0; i < max && p[i] >= ' ' && p[i] <= '~' && l->n < (int)sizeof l->b - 2; i++)
        l->b[l->n++] = p[i];
}

static void write_line(struct line *l)
{
    const char *p = log_path;
    int fd;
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

static void log_line(struct line *l)
{
    unsigned n;
    if (!log_path || quiet)
        return;
    n = __sync_add_and_fetch(&lines, 1);
    if (n > log_max)
        return;
    if (n == log_max) {     /* the last line says why the log stops */
        l->n = 0;
        put_kd(l, "[set] log full: ", log_max);
        put_s(l, " lines, the rest is not logged");
    }
    write_line(l);
}

static const char *base_name(const char *s)
{
    const char *b = s;
    for (; s && *s; s++)
        if (*s == '/')
            b = s + 1;
    return b;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

/* "libObj.so+0x5244f1", or another library's name and offset (dladdr; logged lines only) */
static void put_where(struct line *l, uintptr_t a)
{
    Dl_info i;
    if (dladdr((void *)a, &i) && i.dli_fname) {
        put_s(l, (uintptr_t)i.dli_fbase == obj_base ? "libObj.so" : base_name(i.dli_fname));
        put_s(l, "+");
        put_x(l, a - (uintptr_t)i.dli_fbase);
    } else if (obj_base && a >= obj_base && a - obj_base < 0xd70000) {   /* libObj's two PT_LOADs */
        put_s(l, "libObj.so+");
        put_x(l, a - obj_base);
    } else {
        put_x(l, a);
    }
}

/* The menu setters' call sites in viewUnified2.so (firmware 1.00): return address -> name */
static const struct { uint32_t ra; const char *what; } vu2_sites[] = {
    { 0x17d89, "ISO menu" }, { 0x1ad47, "WB menu" }, { 0x29a23, "Creative Style menu" },
    { 0x2b2ef, "custom WB 0x61" }, { 0x2b305, "custom WB 9" }, { 0x2b391, "custom WB 0x12" },
    { 0x2b3db, "custom WB 0x15" },
};

/* the menu setter at return address a, or 0 (dladdr: only for calls about to be logged) */
static const char *site_name(uintptr_t a)
{
    Dl_info i;
    unsigned k;
    if (!dladdr((void *)a, &i) || !i.dli_fname || !same(base_name(i.dli_fname), "viewUnified2.so"))
        return 0;
    for (k = 0; k < sizeof vu2_sites / sizeof vu2_sites[0]; k++)
        if (a - (uintptr_t)i.dli_fbase == vu2_sites[k].ra)
            return vu2_sites[k].what;
    return 0;
}

static void put_site(struct line *l, uintptr_t a)
{
    const char *s = site_name(a);
    if (s) {
        put_s(l, " (");
        put_s(l, s);
        put_s(l, ")");
    }
}

static void put_ms(struct line *l)
{
    long ts[2] = { 0, 0 };
    sys2(NR_CLOCK_GETTIME, CLOCK_MONO, (long)ts);
    put_u(l, (uint32_t)ts[0], 1);
    put_s(l, ".");
    put_u(l, (uint32_t)ts[1] / 1000000u, 3);
}

/* ---- Sony's objects (read only, with sanity checks) ---- */

static int ok_ptr(uintptr_t p) { return p >= 0x1000 && !(p & 3); }

/* the ParamList's entries: n (at most max) ParamBase pointers; -1 = not a list we understand */
static int plist_items(long pl, const uint32_t *const **items, int max)
{
    const uint32_t *vec;
    unsigned n;
    if (!ok_ptr(pl) || !ok_ptr(((const uint32_t *)pl)[0]))
        return -1;
    vec = (const uint32_t *)((const uint32_t *)pl)[0];
    if (vec[1] < vec[0] || (vec[0] & 3) || (vec[1] & 3) || vec[1] - vec[0] > 4 * 64)
        return -1;
    if (vec[1] != vec[0] && !ok_ptr(vec[0]))
        return -1;
    n = (vec[1] - vec[0]) / 4;
    *items = (const uint32_t *const *)vec[0];
    return (int)n < max ? (int)n : max;
}

/* hash of a list's (key, type, value) entries, for "did it change" */
static uint32_t plist_hash(long pl)
{
    const uint32_t *const *it;
    uint32_t h = 2166136261u;
    int i, n = plist_items(pl, &it, 24);
    if (n < 0)
        return 1;
    for (i = 0; i < n; i++) {
        const uint32_t *p = it[i];
        if (!ok_ptr((uintptr_t)p))
            continue;
        h = (h ^ p[2]) * 16777619u;
        h = (h ^ p[1]) * 16777619u;
        h = (h ^ p[3]) * 16777619u;
    }
    return h ^ (uint32_t)n;
}

/* " k1ed=0x11 k13c=-1 k1f6:t2=0x1": PrmNumber (type 1) key=value, other types key:type=raw */
static void put_params(struct line *l, long pl, int max)
{
    const uint32_t *const *it;
    int i, n = plist_items(pl, &it, 64);
    if (n < 0) {
        put_s(l, pl ? " params?" : " (no list)");
        return;
    }
    if (!n)
        put_s(l, " (empty)");
    for (i = 0; i < n && i < max; i++) {
        const uint32_t *p = it[i];
        if (!ok_ptr((uintptr_t)p)) {
            put_s(l, " ?");
            continue;
        }
        put_s(l, " k");
        put_hex(l, p[2], 0);
        if (p[1] != 1)
            put_kd(l, ":t", p[1]);
        put_s(l, "=");
        put_val(l, p[3]);
    }
    if (n > max)
        put_kd(l, " +", n - max);
}

static uint32_t ev_id(long ev)
{
    return ok_ptr(ev) ? ((const uint32_t *)ev)[1] : 0;
}

/* " ev=0x11004003 d=2 b=0 k1ed=0x11 k7=0xb k8=0x1200b03f" */
static void put_event(struct line *l, long ev, int max)
{
    const uint8_t *e = (const uint8_t *)ev;
    if (!ok_ptr(ev)) {
        put_kx(l, " ev*=", ev);
        return;
    }
    put_kx(l, " ev=", ((const uint32_t *)ev)[1]);
    put_kd(l, " d=", e[8]);
    put_kd(l, " b=", e[9]);
    put_params(l, ((const uint32_t *)ev)[3], max);
}

/* model command events: 0x12000000 + model * 0x1000 + command (libObj 0x272888) */
static void put_cmd(struct line *l, uint32_t cmd)
{
    put_kx(l, " cmd=", cmd);
    if ((cmd >> 24) == 0x12 && ((cmd >> 12) & 0xfff) == 0xb) {
        put_kx(l, " (CAMERA cmd ", cmd & 0xfff);
        put_s(l, ")");
    }
}

static uint32_t str_hash(const char *p)
{
    uint32_t h = 2166136261u;
    int i;
    for (i = 0; p && i < 48 && p[i] >= ' ' && p[i] <= '~'; i++)
        h = (h ^ (uint8_t)p[i]) * 16777619u;
    return h;
}

/* 4 bytes at p, read byte by byte (backup data: any alignment), little endian */
static uint32_t peek4(long p)
{
    const uint8_t *b = (const uint8_t *)p;
    if ((uintptr_t)p < 0x1000)
        return 0xeeeeeeeeu;
    return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
}

static uint32_t evmgr_now(void)
{
    return g_evtmgr ? (uint32_t)(uintptr_t)*g_evtmgr : 0;
}

static void put_mgr(struct line *l, uint32_t mgr)
{
    put_kx(l, " mgr=", mgr);
    if (mgr && mgr == evmgr_now())
        put_s(l, " (=g_pEvtMgr)");
}

/* ---- set-up ---- */

static uintptr_t base_of(void *p)
{
    Dl_info i;
    return (p && dladdr(p, &i)) ? (uintptr_t)i.dli_fbase : 0;
}

static void *get(int c)
{
    if (!real[c])
        real[c] = dlsym(RTLD_NEXT, cand[c].sym);
    return real[c];
}

static void setup(void)
{
    const char *v;
    struct line l;
    int i;

    if (!__sync_bool_compare_and_swap(&state, 0, 1))
        return;
    log_path = getenv("NEX5N_PROBE_LOG");
    if (!log_path || !*log_path)
        log_path = getenv("NEX5N_LOG");
    if (log_path && !*log_path)
        log_path = 0;
    if ((v = getenv("NEX5N_PROBE_MAX")) && *v >= '0' && *v <= '9') {
        log_max = 0;
        for (; *v >= '0' && *v <= '9' && log_max <= LOG_CEILING; v++)
            log_max = log_max * 10 + (*v - '0');
        if (log_max > LOG_CEILING || log_max < 1)
            log_max = LOG_CEILING;
    }
    quiet = getenv("NEX5N_PROBE_OFF") != 0;
    for (i = 0; i < N_C; i++)
        get(i);
    obj_base = base_of(real[R_REQ]);
    if (obj_base)
        g_evtmgr = (void *const volatile *)dlsym(RTLD_NEXT, "g_pEvtMgr");
    if (!real[R_REQ] && log_path && !(log_path[0] == '-' && !log_path[1]))
        log_path = 0;       /* not im.elf: silent */
    if (log_path && !quiet) {
        l.n = 0;
        put_kd(&l, "[set] load pid=", getpid());
        put_kx(&l, " libObj=", obj_base);
        put_s(&l, " g_pEvtMgr=");
        if (g_evtmgr)
            put_where(&l, (uintptr_t)g_evtmgr);
        else
            put_s(&l, "NOT FOUND");
        put_kd(&l, " max=", log_max);
        log_line(&l);
        for (i = 0; i < N_C; i++) {
            l.n = 0;
            put_s(&l, "[set] real ");
            put_s(&l, cand[i].tag);
            put_s(&l, " ");
            put_s(&l, cand[i].name);
            put_s(&l, " = ");
            if (real[i])
                put_where(&l, (uintptr_t)real[i]);
            else
                put_s(&l, "NOT FOUND");
            if (cand[i].site)
                put_kx(&l, " site libObj.so+", cand[i].site);
            log_line(&l);
        }
    }
    __sync_synchronize();
    state = 2;
}

__attribute__((constructor)) static void setprobe_init(void)
{
    setup();
}

static void put_counts(struct line *l)
{
    int i;
    put_s(l, " |");
    for (i = 0; i < N_C; i++) {
        put_s(l, " ");
        put_s(l, cand[i].tag);
        put_s(l, "=");
        put_u(l, count[i], 1);
    }
}

__attribute__((destructor)) static void setprobe_fini(void)
{
    struct line l;
    int c;
    if (state != 2 || !log_path || quiet)
        return;
    for (c = 0; c < N_C; c++) {
        if (!count[c])
            continue;
        l.n = 0;
        put_s(&l, "[set] total ");
        put_s(&l, cand[c].tag);
        put_s(&l, " ");
        put_s(&l, cand[c].name);
        put_kd(&l, " = ", count[c]);
        put_kd(&l, " (not logged ", dropped[c]);
        put_s(&l, ")");
        log_line(&l);
    }
}

/* ---- gating: per candidate, a table of the things it was called about ----
 * A slot is one thing (a model + command, a backup id, a manager + call site...). Its first
 * `first` calls are logged; after that a call is logged only if the thing's values changed since
 * its last call, up to `cap` lines for that thing. A full table logs nothing new. */
#define NSLOT 80
#define QMAP N_C                    /* Q's second table: one line per (manager, call site) */
struct slot { volatile uint32_t used, key, hash, n; };
static struct slot slots[N_C + 1][NSLOT];

static int gate(int t, uint32_t key, uint32_t hash, unsigned first, unsigned cap)
{
    struct slot *s = 0;
    unsigned lg;
    int i, log;
    for (i = 0; i < NSLOT && !s; i++) {
        struct slot *x = &slots[t][i];
        if (x->used == 2 && x->key == key) {
            s = x;
        } else if (x->used == 0 && __sync_bool_compare_and_swap(&x->used, 0, 1)) {
            x->key = key;
            x->hash = hash;
            x->n = 0;
            __sync_synchronize();
            x->used = 2;
            s = x;
        }
    }
    if (!s)
        return 0;
    lg = s->n;
    log = lg < first || (hash != s->hash && lg < cap);
    s->hash = hash;
    if (log)
        __sync_fetch_and_add(&s->n, 1);
    return log;
}

static int at_site(int c, uintptr_t ra)
{
    return obj_base && cand[c].site && ra - obj_base == cand[c].site;
}

/* Starts "[set] R#12 t=123.456 tid=345 ra=viewUnified2.so+0x17d89" if this call is to be
 * logged: `want` from the gate, and the candidate's budget and the log's room left. */
static int begin(struct line *l, int c, unsigned k, uintptr_t ra, int want)
{
    if (state != 2 || !log_path || quiet || lines >= log_max)
        return 0;
    if (!want) {
        __sync_fetch_and_add(&dropped[c], 1);
        return 0;
    }
    if (__sync_fetch_and_add(&logged[c], 1) >= cand[c].budget) {
        __sync_fetch_and_add(&dropped[c], 1);
        return 0;
    }
    l->n = 0;
    put_s(l, "[set] ");
    put_s(l, cand[c].tag);
    put_s(l, "#");
    put_u(l, k + 1, 1);
    put_s(l, " t=");
    put_ms(l);
    put_kd(l, " tid=", sys2(NR_GETTID, 0, 0));
    put_s(l, " ra=");
    put_where(l, ra);
    if (at_site(c, ra))
        put_s(l, "*");      /* the call site expected on the camera */
    return 1;
}

/* logging is off or the log is full: skip the reading and hashing */
static int idle(void)
{
    return state != 2 || !log_path || quiet || lines >= log_max;
}

#define ENTER(c)                                                    \
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);          \
    unsigned k;                                                     \
    struct line l;                                                  \
    if (state == 0)                                                 \
        setup();                                                    \
    k = __sync_fetch_and_add(&count[c], 1)

/* ---- the wrappers ---- */

/* ViewBase::requestModelExecute(const char *model, ulong cmd, ParamList *): the menus' "set".
 * The list goes into the event (the queue owns it after the call): read it first. Calls from
 * other sites than the menu setters (vu2_sites) get at most R_OTHER of R's lines, so other
 * views' requests at start-up can't use up the lines the menus need. */
#define R_OTHER 250
static volatile unsigned r_other;

EXPORT long _ZN8ViewBase19requestModelExecuteEPKcmP9ParamList(long self, long model, long cmd, long pl)
{
    ENTER(R_REQ);
    fn4 f = (fn4)get(R_REQ);
    int want = 0;
    if (!idle()) {
        want = gate(R_REQ, str_hash((const char *)model) * 31 + (uint32_t)cmd, plist_hash(pl), 12, 40);
        if (want && !site_name(ra) && __sync_fetch_and_add(&r_other, 1) >= R_OTHER)
            want = 0;
    }
    if (!idle() && begin(&l, R_REQ, k, ra, want)) {
        put_site(&l, ra);
        if (ok_ptr(self))
            put_kd(&l, " view=", ((const int32_t *)self)[6]);
        put_s(&l, " model=");
        put_str(&l, (const char *)model, 40);
        put_kx(&l, " cmd=", cmd);
        put_s(&l, " params");
        put_params(&l, pl, 12);
        log_line(&l);
    }
    return f ? f(self, model, cmd, pl) : 0;
}

/* AbstractUtilityManager::createRequestModelExecuteEvent(int model, ulong cmd, ParamList *):
 * the numbers the event really carries (model id, command event id). The new event belongs to
 * the caller until it is pushed: read it after the call. */
EXPORT long _ZN22AbstractUtilityManager30createRequestModelExecuteEventEimP9ParamList(long self,
    long model, long cmd, long pl)
{
    ENTER(E_MKEV);
    fn4 f = (fn4)get(E_MKEV);
    uint32_t h = idle() ? 0 : plist_hash(pl);
    long r = f ? f(self, model, cmd, pl) : 0;
    if (!idle() && begin(&l, E_MKEV, k, ra, gate(E_MKEV, (uint32_t)model * 0x10000u ^ (uint32_t)cmd, h, 12, 40))) {
        put_kx(&l, " model=", model);
        put_cmd(&l, cmd);
        put_s(&l, " ->");
        put_event(&l, r, 14);
        put_kx(&l, " this=", self);
        if (k % 32 == 31)
            put_counts(&l);
        log_line(&l);
    }
    return r;
}

/* View::requestApplicationExecute(Event *): adds the view's id (param 6) and pushes the event
 * to the view's EventManager (view +0x24 -> +0x10). Read before: the queue owns it after. */
EXPORT long _ZN4View25requestApplicationExecuteEP5Event(long self, long ev)
{
    ENTER(A_APPEX);
    fn2 f = (fn2)get(A_APPEX);
    uint32_t id = ev_id(ev), view = ok_ptr(self) ? ((const uint32_t *)self)[6] : 0;
    int exec = (id >> 8) == (EV_MODEL_EXEC >> 8);
    if (!idle() && begin(&l, A_APPEX, k, ra,
                         exec ? gate(A_APPEX, id ^ view << 20, plist_hash(((const uint32_t *)ev)[3]), 20, 40)
                              : gate(A_APPEX, id, 0, 3, 3))) {
        uint32_t x = ok_ptr(self) ? ((const uint32_t *)self)[9] : 0;
        put_kd(&l, " view=", (int32_t)view);
        put_mgr(&l, ok_ptr(x) ? ((const uint32_t *)x)[4] : 0);
        put_event(&l, ev, 14);
        log_line(&l);
    }
    return f ? f(self, ev) : 0;
}

/* a PrmNumber's value in a list, or dflt */
static uint32_t plist_get(long pl, uint32_t key, uint32_t dflt)
{
    const uint32_t *const *it;
    int i, n = plist_items(pl, &it, 24);
    for (i = 0; i < n; i++)
        if (ok_ptr((uintptr_t)it[i]) && it[i][2] == key && it[i][1] == 1)
            return it[i][3];
    return dflt;
}

/* EventManager::push(Event *): hot (idle chatter several times a second). Logged: model execute
 * requests and bounces, per call site and command (key 8): the first 6 and changes, 12 at most;
 * other events once per (manager, call site) pair, so the log shows which queue each path uses.
 * Read before forwarding: another thread may pop the event at once. */
EXPORT long _ZN12EventManager4pushEP5Event(long self, long ev)
{
    ENTER(Q_QUEUE);
    fn2 f = (fn2)get(Q_QUEUE);
    if (!idle()) {
        uint32_t id = ev_id(ev);
        int want;
        if (id == EV_MODEL_EXEC || id == EV_MODEL_BOUNCE) {
            long pl = ((const uint32_t *)ev)[3];
            want = gate(Q_QUEUE, ((uint32_t)ra * 2654435761u ^ id) + plist_get(pl, 8, 0) * 31, plist_hash(pl), 6, 12);
        } else
            want = gate(QMAP, (uint32_t)ra * 2654435761u ^ (uint32_t)self, 0, 1, 1);
        if (begin(&l, Q_QUEUE, k, ra, want)) {
            put_mgr(&l, self);
            put_event(&l, ev, 14);
            log_line(&l);
        }
    }
    return f ? f(self, ev) : 0;
}

/* ViewBase::getModelInfo(const char *model, int info, ParamList *out, const ParamList *in):
 * the menus read the current values this way (synchronous, on the main thread). */
EXPORT long _ZN8ViewBase12getModelInfoEPKciP9ParamListPKS2_(long self, long model, long info, long out, long in)
{
    ENTER(G_INFO);
    fn5 f = (fn5)get(G_INFO);
    uint32_t hin = idle() ? 0 : plist_hash(in);
    long r = f ? f(self, model, info, out, in) : 0;
    if (!idle() && begin(&l, G_INFO, k, ra,
                         gate(G_INFO, str_hash((const char *)model) * 31 + (uint32_t)info + hin * 131,
                              plist_hash(out) ^ (uint32_t)r * 7, 2, 12))) {
        if (ok_ptr(self))
            put_kd(&l, " view=", ((const int32_t *)self)[6]);
        put_s(&l, " model=");
        put_str(&l, (const char *)model, 40);
        put_kx(&l, " info=", info);
        put_kd(&l, " rc=", r);
        put_s(&l, " in");
        put_params(&l, in, 4);
        put_s(&l, " out");
        put_params(&l, out, 10);
        log_line(&l);
    }
    return r;
}

/* BackupManager::Bkup_Write(int id, const void *data) (static): calls Backup_write(0x107, ...).
 * The size depends on the id; the first 4 bytes are shown, little endian. */
EXPORT long _ZN13BackupManager10Bkup_WriteEiPKv(long id, long data)
{
    ENTER(W_BKW);
    fn2 f = (fn2)get(W_BKW);
    uint32_t v = idle() ? 0 : peek4(data);
    if (!idle() && begin(&l, W_BKW, k, ra, gate(W_BKW, (uint32_t)id, v, 3, 10))) {
        put_site(&l, ra);
        put_kx(&l, " id=", id);
        put_kx(&l, " data=", v);
        log_line(&l);
    }
    return f ? f(id, data) : 0;
}

EXPORT long _ZN13BackupManager9Bkup_ReadEiPv(long id, long data)
{
    ENTER(B_BKR);
    fn2 f = (fn2)get(B_BKR);
    long r = f ? f(id, data) : 0;
    uint32_t v = idle() ? 0 : peek4(data);
    if (!idle() && begin(&l, B_BKR, k, ra, gate(B_BKR, (uint32_t)id, v, 1, 6))) {
        put_kx(&l, " id=", id);
        put_kx(&l, " data=", v);
        log_line(&l);
    }
    return r;
}

/* libbackup's Backup_write(int mode, int id, const void *data): mode 0x107 (Bkup_Write retries
 * with 0x87). Every library's backup writes, the camera model's included. */
EXPORT long Backup_write(long mode, long id, long data)
{
    ENTER(K_BACKUP);
    fn3 f = (fn3)get(K_BACKUP);
    uint32_t v = idle() ? 0 : peek4(data);
    long r = f ? f(mode, id, data) : 0;
    if (!idle() && begin(&l, K_BACKUP, k, ra, gate(K_BACKUP, (uint32_t)id, v ^ (uint32_t)mode, 3, 10))) {
        put_kx(&l, " mode=", mode);
        put_kx(&l, " id=", id);
        put_kx(&l, " data=", v);
        put_kd(&l, " rc=", r);
        log_line(&l);
    }
    return r;
}
