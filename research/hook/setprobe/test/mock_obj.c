/* mock_obj.c: a stand-in libObj.so for testing the settings probe (research/hook/setprobe/test/run.sh).
 *
 * Exports the eight probed functions under their real names (C++ members take `this` first; the
 * two BackupManager functions are static) and, like libObj, calls them through its own PLT:
 *   ViewBase::requestModelExecute(view, model, cmd, list): model id ("model/CAMERA" = 0xb) and
 *     command event (0x12000000 + model * 0x1000 + cmd), then createRequestModelExecuteEvent and
 *     View::requestApplicationExecute
 *   createRequestModelExecuteEvent: Event 0x11004003, dest 2, queue byte 0, the list, keys 7 and 8
 *   View::requestApplicationExecute: key 6 = the view's id (+0x18), EventManager::push to the
 *     view's manager (+0x24 -> +0x10), which is g_pEvtMgr
 *   EventManager::push on the app queue runs the "model": applies CAMERA commands 0x3f (ISO),
 *     0x12 (WB) and 0x26 (Creative Style) to a state table, saves ISO with Backup_write; a busy
 *     model hands the request back (Event 0x11004004, dest 4) to the model manager's queue
 *   ViewBase::getModelInfo: answers from the state table
 *   BackupManager::Bkup_Write -> Backup_write(0x107, ...), again with 0x87 when it returns -1
 *   BackupManager::Bkup_Read: from a table
 * Every real function folds its arguments into a checksum and returns a value derived from them;
 * callers check what they get back, so the test can tell if the probe changed anything. */
#include <stdint.h>

/* ---- the eight, as libObj / libbackup export them ---- */
long _ZN8ViewBase19requestModelExecuteEPKcmP9ParamList(long self, long model, long cmd, long pl);
long _ZN22AbstractUtilityManager30createRequestModelExecuteEventEimP9ParamList(long self, long model,
    long cmd, long pl);
long _ZN4View25requestApplicationExecuteEP5Event(long self, long ev);
long _ZN12EventManager4pushEP5Event(long self, long ev);
long _ZN8ViewBase12getModelInfoEPKciP9ParamListPKS2_(long self, long model, long info, long out, long in);
long _ZN13BackupManager10Bkup_WriteEiPKv(long id, long data);
long _ZN13BackupManager9Bkup_ReadEiPv(long id, long data);
long Backup_write(long mode, long id, long data);

/* ---- Sony's layouts ---- */
struct prm { const void *vptr; uint32_t type, key; int32_t value; };   /* PrmNumber: type 1 */
struct vec { struct prm **begin, **end, **cap; };
struct plist { struct vec *v; int *ref; };
struct event { int *ref; uint32_t id; uint8_t dest, b, pad[2]; struct plist *pl; };

enum { S_REQ, S_MKEV, S_APPEX, S_QUEUE, S_INFO, S_BKW, S_BKR, S_BACKUP, S_APPLIED, S_BOUNCE, S_BAD,
       S_ARGSUM, S_QSUM, S_RETSUM, S_N };
static long st[S_N];

static void mix(long v) { st[S_ARGSUM] = st[S_ARGSUM] * 31 + v; }
static void mixp(long p) { mix(p - (long)st); }    /* a pointer, independent of the load address */
static void ret(long v) { st[S_RETSUM] = st[S_RETSUM] * 37 + v; }

static const char vtbl_prmnumber[8];

/* the queues and the utility manager; g_pEvtMgr is libObj's exported pointer to the app queue */
static char app_mgr[16], model_mgr[16], util[16];
void *g_pEvtMgr = app_mgr;

/* views: +0x18 id, +0x24 -> object whose +0x10 is the view's EventManager, +0x7c utility manager */
struct viewapp { int32_t pad[4]; void *mgr; };
static struct viewapp vapp = { { 0 }, app_mgr };
#define NVIEW 6
static int32_t views[NVIEW][40];

/* events and parameters, from pools (reused round robin; the test runs synchronously) */
#define NEV 32
#define NPRM 256
static struct event evs[NEV];
static struct plist own_pl[NEV];
static struct vec own_vec[NEV];
static struct prm *own_slots[NEV][8];
static int ev_refs[NEV], pl_refs[NEV];
static unsigned next_ev, next_prm;
static struct prm prms[NPRM];

static int32_t state[0x400];        /* the CAMERA model: value per key */
static int busy;
#define NBK 64
static struct { int32_t id; uint8_t data[4]; } bk[NBK];   /* backup: id -> 4 bytes */

static struct prm *new_prm(uint32_t key, int32_t value)
{
    struct prm *p = &prms[next_prm++ % NPRM];
    p->vptr = vtbl_prmnumber;
    p->type = 1;
    p->key = key;
    p->value = value;
    return p;
}

static void add(struct plist *pl, uint32_t key, int32_t value)
{
    if (pl->v->end < pl->v->cap)
        *pl->v->end++ = new_prm(key, value);
    else
        st[S_BAD]++;
}

static struct event *new_event(uint32_t id, uint8_t dest, struct plist *pl)
{
    unsigned i = next_ev++ % NEV;
    struct event *e = &evs[i];
    ev_refs[i] = 1;
    e->ref = &ev_refs[i];
    e->id = id;
    e->dest = dest;
    e->b = 0;
    if (!pl) {
        own_vec[i].begin = own_vec[i].end = own_slots[i];
        own_vec[i].cap = own_slots[i] + 8;
        own_pl[i].v = &own_vec[i];
        pl_refs[i] = 1;
        own_pl[i].ref = &pl_refs[i];
        pl = &own_pl[i];
    }
    e->pl = pl;
    return e;
}

static int32_t get_param(const struct plist *pl, uint32_t key, int32_t dflt)
{
    struct prm **p;
    if (!pl)
        return dflt;
    for (p = pl->v->begin; p < pl->v->end; p++)
        if ((*p)->key == key)
            return (*p)->value;
    return dflt;
}

static void mix_list(const struct plist *pl)
{
    struct prm **p;
    if (!pl) {
        mix(-1);
        return;
    }
    for (p = pl->v->begin; p < pl->v->end; p++) {
        mix((*p)->key);
        mix((*p)->type);
        mix((*p)->value);
    }
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

/* ---- the real functions ---- */

long _ZN8ViewBase19requestModelExecuteEPKcmP9ParamList(long self, long model, long cmd, long pl)
{
    int32_t *v = (int32_t *)self;
    long id = same((const char *)model, "model/CAMERA") ? 0xb
            : same((const char *)model, "model/STILL_REC") ? 0xf : 100;
    long ev, r;
    st[S_REQ]++;
    mix(v[6]);
    mix(((const char *)model)[6]);
    mix(cmd);
    mix_list((const struct plist *)pl);
    ev = _ZN22AbstractUtilityManager30createRequestModelExecuteEventEimP9ParamList(v[31], id,
        0x12000000 + id * 0x1000 + cmd, pl);
    if (((struct event *)ev)->id != 0x11004003)
        st[S_BAD]++;
    r = _ZN4View25requestApplicationExecuteEP5Event(self, ev);
    if (r != 0x6000 + (long)(((struct event *)ev)->id & 0xff) + v[6])
        st[S_BAD]++;
    return 0x1000 + cmd;
}

long _ZN22AbstractUtilityManager30createRequestModelExecuteEventEimP9ParamList(long self, long model,
    long cmd, long pl)
{
    struct event *e;
    st[S_MKEV]++;
    mixp(self);
    mix(model);
    mix(cmd);
    mix_list((const struct plist *)pl);
    e = new_event(0x11004003, 2, (struct plist *)pl);
    add(e->pl, 7, model);
    add(e->pl, 8, cmd);
    return (long)e;
}

long _ZN4View25requestApplicationExecuteEP5Event(long self, long ev)
{
    int32_t *v = (int32_t *)self;
    struct event *e = (struct event *)ev;
    long r;
    st[S_APPEX]++;
    mix(v[6]);
    mix(e->id);
    add(e->pl, 6, v[6]);
    r = _ZN12EventManager4pushEP5Event((long)((struct viewapp *)v[9])->mgr, ev);   /* via the PLT */
    if (r != 0x4000 + (long)(e->id & 0xff))
        st[S_BAD]++;
    return 0x6000 + (e->id & 0xff) + v[6];
}

/* the model, on the app queue (the real one runs on the main thread, after the queue) */
static void run_model(struct event *e)
{
    int32_t model = get_param(e->pl, 7, -1), cmd = get_param(e->pl, 8, -1);
    struct prm **p;
    long r;
    if (busy) {                     /* ModelManager: not ready, hand the request back */
        struct event *b = new_event(0x11004004, 4, e->pl);
        st[S_BOUNCE]++;
        r = _ZN12EventManager4pushEP5Event((long)model_mgr, (long)b);
        if (r != 0x4004)
            st[S_BAD]++;
        return;
    }
    if (model != 0xb || (cmd & 0xfffff000) != 0x1200b000)
        return;
    cmd &= 0xfff;
    if (cmd != 0x3f && cmd != 0x12 && cmd != 0x26)
        return;
    for (p = e->pl->v->begin; p < e->pl->v->end; p++)
        if ((*p)->key > 8 && (*p)->key < 0x400)
            state[(*p)->key] = (*p)->value;
    st[S_APPLIED]++;
    if (cmd == 0x3f) {              /* the model saves ISO (made up: the real model isn't traced) */
        r = Backup_write(0x107, 0x1070500 + 0xed, (long)&state[0x1ed]);
        if (r != 0)
            st[S_BAD]++;
    }
}

long _ZN12EventManager4pushEP5Event(long self, long ev)
{
    struct event *e = (struct event *)ev;
    st[S_QUEUE]++;
    mixp(self);
    mix(e->id);
    mix(e->dest);
    mix(e->b);
    st[S_QSUM] = st[S_QSUM] * 31 + e->id;
    if (e->id == 0x11004003) {
        mix_list(e->pl);
        if (self == (long)app_mgr)
            run_model(e);
        else
            st[S_BAD]++;
    }
    return 0x4000 + (e->id & 0xff);
}

long _ZN8ViewBase12getModelInfoEPKciP9ParamListPKS2_(long self, long model, long info, long out, long in)
{
    struct plist *o = (struct plist *)out;
    int32_t extra = get_param((const struct plist *)in, 0x99, 0);
    st[S_INFO]++;
    mix(((int32_t *)self)[6]);
    mix(((const char *)model)[6]);
    mix(info);
    mix_list((const struct plist *)in);
    if (!o)
        return -1;
    o->v->end = o->v->begin;        /* the caller's list, refilled */
    if (same((const char *)model, "model/CAMERA")) {
        add(o, info, state[info & 0x3ff]);
        add(o, info + 1, state[(info + 1) & 0x3ff] + extra);
    } else {
        add(o, info, 0);
    }
    return 1 + extra;
}

long Backup_write(long mode, long id, long data)
{
    const uint8_t *d = (const uint8_t *)data;
    int i;
    st[S_BACKUP]++;
    mix(mode);
    mix(id);
    mix(d[0] | d[1] << 8 | d[2] << 16 | d[3] << 24);
    if (mode == 0x107 && (id & 0xff) == 0x99)
        return -1;                  /* Bkup_Write tries again with 0x87 */
    for (i = 0; i < NBK; i++)
        if (bk[i].id == id || bk[i].id == 0) {
            bk[i].id = id;
            bk[i].data[0] = d[0], bk[i].data[1] = d[1], bk[i].data[2] = d[2], bk[i].data[3] = d[3];
            return 0;
        }
    st[S_BAD]++;
    return -2;
}

long _ZN13BackupManager10Bkup_WriteEiPKv(long id, long data)
{
    long r;
    st[S_BKW]++;
    mix(id);
    r = Backup_write(0x107, id, data);                  /* via the PLT, as libObj does */
    if (r == -1)
        r = Backup_write(0x87, id, data);
    return 0x2000 + r;
}

long _ZN13BackupManager9Bkup_ReadEiPv(long id, long data)
{
    uint8_t *d = (uint8_t *)data;
    int i;
    st[S_BKR]++;
    mix(id);
    for (i = 0; i < NBK && bk[i].id; i++)
        if (bk[i].id == id) {
            d[0] = bk[i].data[0], d[1] = bk[i].data[1], d[2] = bk[i].data[2], d[3] = bk[i].data[3];
            return 0;
        }
    d[0] = id & 0x7f, d[1] = d[2] = d[3] = 0;           /* a default */
    return 1;
}

/* ---- for the test program ---- */

long mock_view(int i, int id)
{
    views[i][6] = id;
    views[i][9] = (int32_t)(long)&vapp;
    views[i][31] = (int32_t)(long)util;
    return (long)views[i];
}

/* boot: reads 20 backup ids twice (the second read gives the same value), then idle traffic on
 * both queues from two call sites, n times each */
int mock_boot(int n)
{
    int32_t v;
    int i, bad = 0;
    long r;
    for (i = 0; i < 40; i++) {
        r = _ZN13BackupManager9Bkup_ReadEiPv(0x1070600 + i % 20, (long)&v);
        ret(r);
        ret(v);
        if (r != 1 || v != ((0x1070600 + i % 20) & 0x7f))
            bad++;
    }
    for (i = 0; i < n; i++) {
        struct event *e = new_event(0x11012006, 4, 0);
        r = _ZN12EventManager4pushEP5Event((long)model_mgr, (long)e);   /* status chatter */
        ret(r);
        e = new_event(0x15070070, 2, 0);
        r = _ZN12EventManager4pushEP5Event((long)app_mgr, (long)e);     /* a timer */
        ret(r);
    }
    return bad;
}

void mock_busy(int b) { busy = b; }
int32_t mock_state(int key) { return state[key & 0x3ff]; }
void mock_ret(long v) { ret(v); }

void mock_stats(long *out)
{
    int i;
    for (i = 0; i < S_N; i++)
        out[i] = st[i];
}
