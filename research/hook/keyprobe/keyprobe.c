/* keyprobe.c: LD_PRELOAD probe for the NEX-5N camera program im.elf (firmware 1.00).
 *
 * Question it answers on the camera: which function sees every key press, and how does the
 * program know which screen is up? The owner presses known keys on known screens; the log shows
 * each candidate's calls with the key decoded. The probe only logs. Every wrapper calls the real
 * function with the same arguments and returns its result unchanged.
 *
 * Candidates (research/hook/keyprobe/README.md has the evidence). All are exported by libObj.so
 * and called through libObj's own PLT (R_ARM_JUMP_SLOT, no DT_SYMBOLIC), so a preloaded definition
 * wins. C++ members take `this` first (r0).
 *
 *   key path: uipc -> InfraInput -> InputService's callback (callback_convert / _dial / _tp)
 *             -> new Event(id, 4, 1) [C] -> AbstractUtilityManager::pushEvent [P]
 *             -> EventManager::push [Q], the app's event queue
 *   P  AbstractUtilityManager::pushEvent(Event *)      ra libObj+0x116089 (the only call site)
 *   Q  EventManager::push(Event *)                     ra libObj+0x5f012d from P; 13 other sites
 *   C  Event::Event(ulong id, uchar dest, uchar)       ra libObj+0x2b5d59 for InputService's events
 *   S  InfraInput::SetCallback(int *id, cb)            ra libObj+0x2b63fb (InputService::toActive)
 *   K  InfraInput::SetEventKeyList(int id, list *, n)  ra libObj+0x2b6425: key code -> event id
 *   G  InfraInput::GetEventStatus(int id, int ev, _InfraInputEvent *out): current state of a key
 *   screen state:
 *   B  blogEventSequence(..., Event *)  ra libObj+0x52401b: ViewBase::Main, after a view's
 *      trigger table took the event (arg 2 = that view's id)
 *   V  blogEventSequence(7 ints)        ViewBase::onLoad (type 4 first load, 5 reload), onUnload (6)
 *   W  blogEventSequence(6 ints)        framework sequence points
 *   O  ViewBase::openView(const char *name, int)  X  ViewBase::closeView(const char *name)
 *   T  IdSoTable::add(int id, const char *so, const char *toInstance): view id <-> library name
 *
 * Event (0x10 bytes): +0 int *refcount, +4 id, +8 u8 dest, +9 u8, +0xc ParamList *.
 * ParamList: +0 -> vector {begin, end, cap} of ParamBase *; ParamBase: +0 vptr, +4 type, +8 key;
 * PrmNumber is type 1, value at +0xc. Key events (id >> 24 == 0x15) carry key 0x1f (ex_info);
 * the wheel's carry 0x1a (current), 0x1b (previous), 0x1f.
 *
 * Rules: no malloc, no locks, never waits. A line is built on the stack and written with
 * open/append/close. At most NEX5N_PROBE_MAX lines per process (default and ceiling 2000: the
 * camera's /tmp is flash), and a budget per candidate, so start-up noise can't use them up. Hot
 * calls that aren't logged cost a few atomic adds. Timestamps and thread ids come from raw
 * syscalls, so libsonyc's NetBSD-style ABI doesn't matter.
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

enum { P_PUSH, Q_QUEUE, C_EVENT, S_SETCB, K_KEYLIST, G_STATUS, B_BLOGEV, V_BLOG7, W_BLOG6,
       O_OPEN, X_CLOSE, T_IDSO, N_C };

static const struct {
    const char *sym, *tag, *name;
    uint32_t site;      /* expected return address in libObj (offset | 1), 0 = many sites */
    uint16_t budget;    /* most lines this candidate may write */
    uint8_t first;      /* calls logged from each new return address, besides "interesting" ones */
} cand[N_C] = {
    { "_ZN22AbstractUtilityManager9pushEventEP5Event", "P", "pushEvent", 0x116089, 1100, 0 },
    { "_ZN12EventManager4pushEP5Event", "Q", "EventManager::push", 0x5f012d, 200, 2 },
    { "_ZN5EventC1Emhh", "C", "Event::Event", 0x2b5d59, 100, 0 },
    { "_ZN10InfraInput11SetCallbackEPiPFviP16_InfraInputEventE", "S", "SetCallback", 0x2b63fb, 40, 255 },
    { "_ZN10InfraInput15SetEventKeyListEiP18_InfraInputKeyListi", "K", "SetEventKeyList", 0x2b6425, 80, 255 },
    { "_ZN10InfraInput14GetEventStatusEiiP16_InfraInputEvent", "G", "GetEventStatus", 0x2b6643, 120, 0 },
    { "_Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiiiP5Event", "B", "blog(ev)", 0x52401b, 600, 0 },
    { "_Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiiii", "V", "blog(7)", 0x5241b1, 300, 3 },
    { "_Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiii", "W", "blog(6)", 0, 60, 2 },
    { "_ZN8ViewBase8openViewEPKci", "O", "openView", 0, 200, 255 },
    { "_ZN8ViewBase9closeViewEPKc", "X", "closeView", 0, 100, 255 },
    { "_ZN9IdSoTable3addEiPKcS1_", "T", "IdSoTable::add", 0, 260, 0 },
};

typedef long (*fn2)(long, long);
typedef long (*fn3)(long, long, long);
typedef long (*fn4)(long, long, long, long);
typedef long (*fn6)(long, long, long, long, long, long);
typedef long (*fn7)(long, long, long, long, long, long, long);

static void *volatile real[N_C];
static volatile unsigned count[N_C], logged[N_C], dropped[N_C];
#define NRA 24
static volatile uintptr_t ra_tab[N_C][NRA];
static volatile unsigned ra_cnt[N_C][NRA];

static uintptr_t obj_base;          /* libObj.so's load base, 0 = unknown */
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

struct line { int n; char b[320]; };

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

static void put_kd(struct line *l, const char *k, long v) { put_s(l, k); put_d(l, v); }
static void put_kx(struct line *l, const char *k, uint32_t v) { put_s(l, k); put_x(l, v); }

/* a C string from the program (view and library names): printable ASCII, at most max bytes */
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
        put_kd(l, "[key] log full: ", log_max);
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

/* "libObj.so+0x116089", or another library's name and offset (dladdr; logged lines only) */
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

static void put_ms(struct line *l)
{
    long ts[2] = { 0, 0 };
    sys2(NR_CLOCK_GETTIME, CLOCK_MONO, (long)ts);
    put_u(l, (uint32_t)ts[0], 1);
    put_s(l, ".");
    put_u(l, (uint32_t)ts[1] / 1000000u, 3);
}

/* ---- events ---- */

/* keys (0x15......) and touch (0x11013001). The rest of group 0x1101 is not: on the camera
 * (2026-12-13) 0x11012006 and 0x11014001/2 came several times a second while idle and filled the
 * log within minutes of boot, so they get only the first calls per site, like other events. */
static int keylike(uint32_t id)
{
    return (id >> 24) == 0x15 || id == 0x11013001;
}

static uint32_t ev_id(long ev)
{
    return ev && !(ev & 3) ? ((const uint32_t *)ev)[1] : 0;
}

/* InputService's event ids (its key list, libObj .data 0xcfae2c). The low nibble of the
 * callback_convert ids: +2 pressed, +1 released, +4 repeat while held (from callback_convert:
 * status 1 -> +2, or +4 when the repeat flag is set; status 0 -> +1). The wheel's ids have none. */
static void put_ev(struct line *l, uint32_t id)
{
    static const char *const tact[14] = { "?", "S1", "S1b", "S2", "POWER", "PLAY", "MOVIE", "MENU",
                                          "ENTER", "UP", "DOWN", "RIGHT", "LEFT", "DELETE" };
    static const char *const grp[7] = { "", "", "REMOTE", "CEC", "USB", "LENS", "SHOE" };
    uint32_t g = id >> 16, n = (id >> 4) & 0xfff, s = id & 15;
    put_kx(l, " ev=", id);
    if (g == 0x1501 && n >= 1 && n <= 13) {
        put_s(l, " ");
        put_s(l, tact[n]);
    } else if (g == 0x1507 && (n == 7 || n == 8)) {
        put_s(l, n == 7 ? " WHEEL_R" : " WHEEL_L");
        return;
    } else if (g == 0x1507 && n >= 4 && n <= 6) {
        put_s(l, n == 6 ? " FINDER" : " EYE");
    } else if (g >= 0x1502 && g <= 0x1506) {
        put_s(l, " ");
        put_s(l, grp[g - 0x1500]);
        put_kd(l, "#", n);
    } else if (id == 0x11013001) {
        put_s(l, " TOUCH");
        return;
    } else {
        return;
    }
    put_s(l, s == 2 ? ".press" : s == 1 ? ".release" : s == 4 ? ".repeat" : s ? ".?" : "");
}

/* the Event's fields and up to 6 parameters: " d=4 k1f=0x0" (PrmNumber), " k20:t3" (others) */
static void put_event(struct line *l, long ev)
{
    const uint32_t *e = (const uint32_t *)ev, *pl, *vec, *p;
    unsigned i, n;
    if (!e || (ev & 3)) {
        put_kx(l, " ev*=", ev);
        return;
    }
    put_ev(l, e[1]);
    put_kd(l, " d=", ((const uint8_t *)e)[8]);
    pl = (const uint32_t *)e[3];
    if (!pl || ((uintptr_t)pl & 3) || !(vec = (const uint32_t *)pl[0]) || ((uintptr_t)vec & 3))
        return;
    if (vec[1] < vec[0] || (vec[0] & 3) || vec[1] - vec[0] > 4 * 16) {
        put_s(l, " params?");
        return;
    }
    n = (vec[1] - vec[0]) / 4;
    for (i = 0; i < n && i < 6; i++) {
        p = ((const uint32_t *const *)vec[0])[i];
        if (!p || ((uintptr_t)p & 3))
            continue;
        put_s(l, " k");
        put_hex(l, p[2], 0);
        if (p[1] == 1) {
            put_kx(l, "=", p[3]);
        } else {
            put_kd(l, ":t", p[1]);
        }
    }
    if (n > 6)
        put_kd(l, " +", n - 6);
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
    obj_base = base_of(real[P_PUSH]);
    if (!real[P_PUSH] && log_path && !(log_path[0] == '-' && !log_path[1]))
        log_path = 0;       /* not im.elf: silent */
    if (log_path && !quiet) {
        l.n = 0;
        put_kd(&l, "[key] load pid=", getpid());
        put_kx(&l, " libObj=", obj_base);
        put_kd(&l, " max=", log_max);
        log_line(&l);
        for (i = 0; i < N_C; i++) {
            l.n = 0;
            put_s(&l, "[key] real ");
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

__attribute__((constructor)) static void keyprobe_init(void)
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

__attribute__((destructor)) static void keyprobe_fini(void)
{
    struct line l;
    int c, i;
    if (state != 2 || !log_path || quiet)
        return;
    for (c = 0; c < N_C; c++) {
        if (!count[c])
            continue;
        l.n = 0;
        put_s(&l, "[key] total ");
        put_s(&l, cand[c].tag);
        put_s(&l, " ");
        put_s(&l, cand[c].name);
        put_kd(&l, " = ", count[c]);
        put_kd(&l, " (not logged ", dropped[c]);
        put_s(&l, ")");
        for (i = 0; i < NRA && ra_tab[c][i] && l.n < 250; i++) {
            put_s(&l, ", ");
            put_where(&l, ra_tab[c][i]);
            put_kd(&l, ": ", ra_cnt[c][i]);
        }
        log_line(&l);
    }
}

/* ---- gating ---- */

static unsigned ra_note(int c, uintptr_t ra)
{
    int i;
    for (i = 0; i < NRA; i++) {
        uintptr_t v = ra_tab[c][i];
        if (v == ra || (v == 0 && (__sync_bool_compare_and_swap(&ra_tab[c][i], 0, ra) || ra_tab[c][i] == ra)))
            return __sync_add_and_fetch(&ra_cnt[c][i], 1);
    }
    return 0xffffffffu;     /* table full: not "new" */
}

static int at_site(int c, uintptr_t ra)
{
    return obj_base && cand[c].site && ra - obj_base == cand[c].site;
}

/* Starts "[key] P#12 t=123.456 tid=345 ra=libObj.so+0x116089*" if this call is to be logged.
 * interesting: always logged (within the budget); otherwise only the first calls per call site. */
static int begin(struct line *l, int c, unsigned k, uintptr_t ra, unsigned at_ra, int interesting)
{
    if (state != 2 || !log_path || quiet || lines >= log_max)
        return 0;
    if (!interesting && at_ra > cand[c].first) {
        __sync_fetch_and_add(&dropped[c], 1);
        return 0;
    }
    if (__sync_fetch_and_add(&logged[c], 1) >= cand[c].budget) {
        __sync_fetch_and_add(&dropped[c], 1);
        return 0;
    }
    l->n = 0;
    put_s(l, "[key] ");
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

#define ENTER(c)                                                    \
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);          \
    unsigned k, at_ra;                                              \
    struct line l;                                                  \
    if (state == 0)                                                 \
        setup();                                                    \
    k = __sync_fetch_and_add(&count[c], 1);                         \
    at_ra = ra_note(c, ra)

/* ---- the wrappers ---- */

/* Holding an arrow sends +4 repeats; log the first 3 of a run, then every 32nd, and say at the
 * next other event how many there were. */
static volatile uint32_t rep_id;
static volatile unsigned rep_run;
static volatile long p_tid;         /* the thread inside P's real call (Q's caller), 0 = none */

EXPORT long _ZN22AbstractUtilityManager9pushEventEP5Event(long self, long ev)
{
    ENTER(P_PUSH);
    fn2 f = (fn2)get(P_PUSH);
    uint32_t id = ev_id(ev);
    unsigned run = 0, ended = 0;
    int key = keylike(id), show = key;
    long r;

    (void)at_ra;            /* counted per call site for the totals; P has one site */

    if (key && (id >> 16) == 0x1501 && (id & 15) == 4) {
        if (rep_id == id) {
            run = ++rep_run;
        } else {
            ended = rep_run;
            rep_id = id;
            rep_run = run = 1;
        }
        show = run <= 3 || run % 32 == 0;
    } else if (key && rep_run) {
        ended = rep_run;
        rep_id = 0;
        rep_run = 0;
    }
    /* read the event before the real call: once queued, another thread owns it */
    /* key events always (repeats thinned); anything else: the first 20 calls */
    if (begin(&l, P_PUSH, k, ra, 0xffffffffu, show || (!key && k < 20))) {
        put_event(&l, ev);
        if (run)
            put_kd(&l, " run=", run);
        if (ended > 3) {
            put_kd(&l, " (after a run of ", ended);
            put_s(&l, " repeats)");
        }
        if (k % 64 == 63)
            put_counts(&l);
        log_line(&l);
    }
    if (key)
        p_tid = sys2(NR_GETTID, 0, 0);
    r = f ? f(self, ev) : 0;
    if (key)
        p_tid = 0;
    return r;
}

EXPORT long _ZN12EventManager4pushEP5Event(long self, long ev)
{
    ENTER(Q_QUEUE);
    fn2 f = (fn2)get(Q_QUEUE);
    uint32_t id = ev_id(ev);
    /* key events from P are already in P's line; key-like events from anywhere else are news */
    int news = keylike(id) && !at_site(Q_QUEUE, ra) && !(p_tid && p_tid == sys2(NR_GETTID, 0, 0));
    if (begin(&l, Q_QUEUE, k, ra, at_ra, news)) {
        put_event(&l, ev);
        put_kx(&l, " mgr=", self);
        log_line(&l);
    }
    return f ? f(self, ev) : 0;
}

EXPORT long _ZN5EventC1Emhh(long self, long id, long dest, long b)
{
    ENTER(C_EVENT);
    fn4 f = (fn4)get(C_EVENT);
    long r = f ? f(self, id, dest, b) : 0;
    int site = at_site(C_EVENT, ra);
    if (begin(&l, C_EVENT, k, ra, at_ra, site ? at_ra <= 3 : keylike(id))) {
        put_ev(&l, id);
        put_kd(&l, " d=", dest & 0xff);
        put_kd(&l, ",", b & 0xff);
        log_line(&l);
    }
    return r;
}

EXPORT long _ZN10InfraInput11SetCallbackEPiPFviP16_InfraInputEventE(long self, long idp, long cb)
{
    ENTER(S_SETCB);
    fn3 f = (fn3)get(S_SETCB);
    long r = f ? f(self, idp, cb) : 0;
    if (begin(&l, S_SETCB, k, ra, at_ra, 1)) {
        put_kx(&l, " this=", self);
        put_s(&l, " cb=");
        put_where(&l, cb);
        if (idp && !(idp & 3))
            put_kd(&l, " id=", *(const int32_t *)idp);
        put_kd(&l, " rc=", r & 0xff);
        log_line(&l);
    }
    return r;
}

/* _InfraInputKeyList: 12 bytes {key code, event id, status (0xfffffffe = none yet)} */
static volatile uintptr_t lists_seen[16];

static int list_first(uintptr_t list)   /* 1 the first time a list pointer comes (16 remembered) */
{
    int i;
    for (i = 0; i < 16; i++) {
        if (lists_seen[i] == list)
            return 0;
        if (!lists_seen[i] && __sync_bool_compare_and_swap(&lists_seen[i], 0, list))
            return 1;
        if (lists_seen[i] == list)
            return 0;
    }
    return 1;
}

EXPORT long _ZN10InfraInput15SetEventKeyListEiP18_InfraInputKeyListi(long self, long id, long list, long n)
{
    ENTER(K_KEYLIST);
    fn4 f = (fn4)get(K_KEYLIST);
    long r = f ? f(self, id, list, n) : 0;
    const uint32_t *e = (const uint32_t *)list;
    int i, j, first = list_first(list);
    if (begin(&l, K_KEYLIST, k, ra, at_ra, 1)) {
        put_kd(&l, " id=", id);
        put_s(&l, " list=");
        put_where(&l, list);
        put_kd(&l, " n=", n);
        put_kd(&l, " rc=", r & 0xff);
        if (!first)
            put_s(&l, " (entries above)");
        log_line(&l);
        for (i = 0; first && e && !(list & 3) && i < n && i < 128; i += 6) {
            if (!begin(&l, K_KEYLIST, k, ra, at_ra, 1))
                break;
            put_kd(&l, " [", i);
            put_s(&l, "]");
            for (j = i; j < i + 6 && j < n; j++) {
                put_kx(&l, " ", e[3 * j]);
                put_kx(&l, ">", e[3 * j + 1]);
            }
            log_line(&l);
        }
    }
    return r;
}

/* _InfraInputEvent (0x18): +0 event id, +4, +8 status (current), +0xc previous, +0x10 ex_info,
 * +0x14 repeat. Logged when an id's returned status changes (the probe remembers 32 ids). */
static volatile uint32_t st_id[32];
static volatile int32_t st_val[32];

EXPORT long _ZN10InfraInput14GetEventStatusEiiP16_InfraInputEvent(long self, long id, long ev, long out)
{
    ENTER(G_STATUS);
    fn4 f = (fn4)get(G_STATUS);
    long r = f ? f(self, id, ev, out) : 0;
    int i, changed = 1;
    for (i = 0; i < 32; i++) {
        if (st_id[i] == (uint32_t)ev) {
            changed = st_val[i] != (int32_t)r;
            st_val[i] = r;
            break;
        }
        if (!st_id[i] && __sync_bool_compare_and_swap(&st_id[i], 0, (uint32_t)ev)) {
            st_val[i] = r;
            break;
        }
    }
    if (begin(&l, G_STATUS, k, ra, at_ra, changed)) {
        put_kd(&l, " id=", id);
        put_ev(&l, ev);
        put_kd(&l, " rc=", r);
        if (out && !(out & 3)) {
            const uint32_t *o = (const uint32_t *)out;
            put_kx(&l, " out=", o[0]);
            put_kx(&l, ",", o[1]);
            put_kd(&l, ",", (int32_t)o[2]);
            put_kd(&l, ",", (int32_t)o[3]);
            put_kx(&l, ",", o[4]);
            put_kx(&l, ",", o[5]);
        }
        log_line(&l);
    }
    return r;
}

/* blogEventSequence(BlogViewOrModel vm, int id, BlogEventSequenceType type, ...): ViewBase::Main
 * calls the Event * overload as (1, view id, 0, view+4, *arg1, *arg2, current event) after the
 * view's trigger table took the event: a key event here was used by that view. */
EXPORT long _Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiiiP5Event(long vm, long id,
    long type, long a, long b, long c, long ev)
{
    ENTER(B_BLOGEV);
    fn7 f = (fn7)get(B_BLOGEV);
    if (begin(&l, B_BLOGEV, k, ra, at_ra, keylike(ev_id(ev)))) {
        put_kd(&l, " vm=", vm);
        put_kd(&l, " view=", id);
        put_kd(&l, " type=", type);
        put_kx(&l, " a=", a);
        put_kx(&l, " b=", b);
        put_kx(&l, " c=", c);
        put_event(&l, ev);
        log_line(&l);
    }
    return f ? f(vm, id, type, a, b, c, ev) : 0;
}

/* ViewBase::onLoad: (1, view id, 4 first load / 5 again, ...); onUnload: (1, view id, 6, ...) */
EXPORT long _Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiiii(long vm, long id,
    long type, long a, long b, long c, long d)
{
    ENTER(V_BLOG7);
    fn7 f = (fn7)get(V_BLOG7);
    uintptr_t off = ra - obj_base;
    int view = obj_base && (off == 0x5241b1 || off == 0x5241df || off == 0x524219);
    if (begin(&l, V_BLOG7, k, ra, at_ra, view)) {
        put_kd(&l, " vm=", vm);
        put_kd(&l, " id=", id);
        put_kd(&l, " type=", type);
        put_kd(&l, " ", a);
        put_kd(&l, ",", b);
        put_kd(&l, ",", c);
        put_kd(&l, ",", d);
        if (view)
            put_s(&l, off == 0x524219 ? " unload" : " load");
        log_line(&l);
    }
    return f ? f(vm, id, type, a, b, c, d) : 0;
}

EXPORT long _Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiii(long vm, long id,
    long type, long a, long b, long c)
{
    ENTER(W_BLOG6);
    fn6 f = (fn6)get(W_BLOG6);
    if (begin(&l, W_BLOG6, k, ra, at_ra, 0)) {
        put_kd(&l, " vm=", vm);
        put_kd(&l, " id=", id);
        put_kd(&l, " type=", type);
        put_kd(&l, " ", a);
        put_kd(&l, ",", b);
        put_kd(&l, ",", c);
        log_line(&l);
    }
    return f ? f(vm, id, type, a, b, c) : 0;
}

/* ViewBase (a View): +0x18 is the view's id (View::getView) */
static void put_view(struct line *l, long self)
{
    if (self && !(self & 3))
        put_kd(l, " from=", ((const int32_t *)self)[6]);
}

EXPORT long _ZN8ViewBase8openViewEPKci(long self, long name, long n)
{
    ENTER(O_OPEN);
    fn3 f = (fn3)get(O_OPEN);
    long r = f ? f(self, name, n) : 0;
    if (begin(&l, O_OPEN, k, ra, at_ra, 1)) {
        put_s(&l, " name=");
        put_str(&l, (const char *)name, 48);
        put_kd(&l, " arg=", n);
        put_view(&l, self);
        put_kx(&l, " rc=", r);
        log_line(&l);
    }
    return r;
}

EXPORT long _ZN8ViewBase9closeViewEPKc(long self, long name)
{
    ENTER(X_CLOSE);
    fn2 f = (fn2)get(X_CLOSE);
    long r = f ? f(self, name) : 0;
    if (begin(&l, X_CLOSE, k, ra, at_ra, 1)) {
        put_s(&l, " name=");
        put_str(&l, (const char *)name, 48);
        put_view(&l, self);
        put_kx(&l, " rc=", r);
        log_line(&l);
    }
    return r;
}

/* logged only for the views' libraries ("view..."), not the models' */
static int is_view_so(const char *s)
{
    int i;
    for (i = 0; s && s[i] && i < 8; i++)
        if ((s[i] | 0x20) == 'v' && (s[i + 1] | 0x20) == 'i' && (s[i + 2] | 0x20) == 'e' && (s[i + 3] | 0x20) == 'w')
            return 1;
    return 0;
}

EXPORT long _ZN9IdSoTable3addEiPKcS1_(long self, long id, long so, long inst)
{
    ENTER(T_IDSO);
    fn4 f = (fn4)get(T_IDSO);
    long r = f ? f(self, id, so, inst) : 0;
    if (begin(&l, T_IDSO, k, ra, at_ra, is_view_so((const char *)so))) {
        put_kd(&l, " id=", id);
        put_s(&l, " so=");
        put_str(&l, (const char *)so, 40);
        put_s(&l, " ");
        put_str(&l, (const char *)inst, 40);
        log_line(&l);
    }
    return r;
}
