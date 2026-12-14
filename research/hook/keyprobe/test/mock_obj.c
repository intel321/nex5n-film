/* mock_obj.c: a stand-in libObj.so for testing the key probe (research/hook/keyprobe/test/run.sh).
 *
 * Exports the twelve probed functions under libObj's mangled names (C++ members take `this` first)
 * and, like the real libObj, calls them through its own PLT:
 *   InputService start: SetCallback + SetEventKeyList for the key list and the wheel list
 *   a key: the registered callback (as InfraInput calls it) builds Event(id, 4, 1) with a PrmNumber
 *     0x1f, then AbstractUtilityManager::pushEvent -> EventManager::push; the shooting view's Main
 *     then logs blogEventSequence(1, view, 0, ..., Event *) if its trigger table takes the event
 *   the wheel: Event(0x15070070/80) with 0x1a, 0x1b, 0x1f, the same way
 *   views: IdSoTable::add, openView/closeView, blogEventSequence 7- and 6-int overloads
 *   other producers: Event::Event + EventManager::push from elsewhere (timers, one key-like event)
 * Object layouts are Sony's (keyprobe.c's header). Every real function folds its arguments into a
 * checksum, returns a value derived from them, and callers check what they get back: the test can
 * tell if the probe changed anything. */
#include <stdint.h>

/* ---- the twelve, as libObj exports them ---- */
long _ZN22AbstractUtilityManager9pushEventEP5Event(long self, long ev);
long _ZN12EventManager4pushEP5Event(long self, long ev);
long _ZN5EventC1Emhh(long self, long id, long dest, long b);
long _ZN10InfraInput11SetCallbackEPiPFviP16_InfraInputEventE(long self, long idp, long cb);
long _ZN10InfraInput15SetEventKeyListEiP18_InfraInputKeyListi(long self, long id, long list, long n);
long _ZN10InfraInput14GetEventStatusEiiP16_InfraInputEvent(long self, long id, long ev, long out);
long _Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiiiP5Event(long, long, long, long, long, long, long);
long _Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiiii(long, long, long, long, long, long, long);
long _Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiii(long, long, long, long, long, long);
long _ZN8ViewBase8openViewEPKci(long self, long name, long n);
long _ZN8ViewBase9closeViewEPKc(long self, long name);
long _ZN9IdSoTable3addEiPKcS1_(long self, long id, long so, long inst);

/* ---- Sony's layouts ---- */
struct prm { const void *vptr; uint32_t type, key; int32_t value; };   /* PrmNumber: type 1 */
struct vec { struct prm **begin, **end, **cap; };
struct plist { struct vec *v; int *ref; };
struct event { int *ref; uint32_t id; uint8_t dest, b, pad[2]; struct plist *pl; };
struct iev { uint32_t code, req; int32_t cur, prev; uint32_t ex, rep; }; /* _InfraInputEvent */
struct keylist { uint32_t key, code; int32_t status; };
typedef void (*input_cb)(int, struct iev *);

enum { S_EVENT, S_PUSH, S_QUEUE, S_SETCB, S_KEYLIST, S_STATUS, S_BLOGEV, S_BLOG7, S_BLOG6, S_OPEN,
       S_CLOSE, S_IDSO, S_BAD, S_ARGSUM, S_QSUM, S_RETSUM, S_N };
static long st[S_N];

static void mix(long v) { st[S_ARGSUM] = st[S_ARGSUM] * 31 + v; }
static void mixp(long p) { mix(p - (long)st); }    /* a pointer, independent of the load address */
static void ret(long v) { st[S_RETSUM] = st[S_RETSUM] * 37 + v; }

/* a pool of events, reused round robin (the test reads them synchronously) */
#define NEV 64
static struct event evs[NEV];
static struct plist pls[NEV];
static struct vec vecs[NEV];
static struct prm prms[NEV][4], *slots[NEV][4];
static int refs[NEV], prefs[NEV];
static unsigned next_ev;
static const char vtbl_prmnumber[8];

static char infra[0xa4], aum[16], evmgr[16], idso[16];
static int32_t root_view[16], stl_view[16];    /* ViewBase: +0x18 the view's id */
static input_cb cbs[8];
static int ncb;
static int32_t key_state[0x20];                 /* status per InputService id, for GetEventStatus */

/* ---- the real functions ---- */

long _ZN5EventC1Emhh(long self, long id, long dest, long b)
{
    struct event *e = (struct event *)self;
    unsigned i = e - evs;
    st[S_EVENT]++;
    mix(id);
    mix(dest & 0xff);
    mix(b & 0xff);
    e->dest = dest;
    e->b = b;
    e->id = id;
    vecs[i].begin = vecs[i].end = slots[i];
    vecs[i].cap = slots[i] + 4;
    pls[i].v = &vecs[i];
    prefs[i] = 1;
    pls[i].ref = &prefs[i];
    e->pl = &pls[i];
    refs[i] = 1;
    e->ref = &refs[i];
    return self;    /* ARM EABI constructors return this */
}

long _ZN12EventManager4pushEP5Event(long self, long ev)
{
    struct event *e = (struct event *)ev;
    st[S_QUEUE]++;
    mixp(self);
    mix(e->id);
    st[S_QSUM] = st[S_QSUM] * 31 + e->id;
    return 0x4000 + st[S_QUEUE];
}

long _ZN22AbstractUtilityManager9pushEventEP5Event(long self, long ev)
{
    long r;
    st[S_PUSH]++;
    mixp(self);
    mix(((struct event *)ev)->id);
    r = _ZN12EventManager4pushEP5Event((long)evmgr, ev);     /* via the PLT, as libObj does */
    if (r != 0x4000 + st[S_QUEUE])
        st[S_BAD]++;
    return 0x5000 + (((struct event *)ev)->id & 0xff);
}

long _ZN10InfraInput11SetCallbackEPiPFviP16_InfraInputEventE(long self, long idp, long cb)
{
    st[S_SETCB]++;
    mixp(self);
    if (ncb >= 8)
        return 0;
    cbs[ncb] = (input_cb)cb;
    *(int *)idp = ncb++;
    return 1;
}

long _ZN10InfraInput15SetEventKeyListEiP18_InfraInputKeyListi(long self, long id, long list, long n)
{
    const struct keylist *k = (const struct keylist *)list;
    int i;
    st[S_KEYLIST]++;
    mixp(self);
    mix(id);
    mix(n);
    for (i = 0; i < n; i++) {
        mix(k[i].key);
        mix(k[i].code);
    }
    return n > 0;
}

long _ZN10InfraInput14GetEventStatusEiiP16_InfraInputEvent(long self, long id, long ev, long out)
{
    struct iev *o = (struct iev *)out;
    int32_t s = ((ev >> 4) & 0x1f) < 0x20 ? key_state[(ev >> 4) & 0x1f] : -2;
    st[S_STATUS]++;
    mixp(self);
    mix(id);
    mix(ev);
    if (o) {
        o->code = ev;
        o->req = 0;
        o->cur = s;
        o->prev = -1;
        o->ex = 0;
        o->rep = 0;
    }
    return s;
}

long _Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiiiP5Event(long vm, long id, long type,
    long a, long b, long c, long ev)
{
    st[S_BLOGEV]++;
    mix(vm); mix(id); mix(type); mix(a); mix(b); mix(c);
    mix(((struct event *)ev)->id);
    return 0x7000 + type + c;
}

long _Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiiii(long vm, long id, long type,
    long a, long b, long c, long d)
{
    st[S_BLOG7]++;
    mix(vm); mix(id); mix(type); mix(a); mix(b); mix(c); mix(d);
    return a + 3 * b + 5 * c + 7 * d;
}

long _Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiii(long vm, long id, long type,
    long a, long b, long c)
{
    st[S_BLOG6]++;
    mix(vm); mix(id); mix(type); mix(a); mix(b); mix(c);
    return a ^ (b << 4) ^ (c << 8);
}

long _ZN8ViewBase8openViewEPKci(long self, long name, long n)
{
    st[S_OPEN]++;
    mix(((int32_t *)self)[6]);
    mix(((const char *)name)[5]);
    mix(n);
    return 0x0b00 + n;
}

long _ZN8ViewBase9closeViewEPKc(long self, long name)
{
    st[S_CLOSE]++;
    mix(((int32_t *)self)[6]);
    mix(((const char *)name)[5]);
    return 0x0c00 + ((const char *)name)[5];
}

long _ZN9IdSoTable3addEiPKcS1_(long self, long id, long so, long inst)
{
    st[S_IDSO]++;
    mixp(self);
    mix(id);
    mix(((const char *)so)[1]);
    mix(((const char *)inst)[1]);
    return id ^ 0x55;
}

/* ---- the program around them ---- */

static struct event *event_new(uint32_t id, int dest, int b)   /* new Event(id, dest, b) */
{
    struct event *e = &evs[next_ev++ % NEV];
    if (_ZN5EventC1Emhh((long)e, id, dest, b) != (long)e)
        st[S_BAD]++;
    return e;
}

static void add_number(struct event *e, uint32_t key, int32_t v)  /* Event::addParameter(PrmNumber) */
{
    unsigned i = e - evs;
    struct vec *v_ = e->pl->v;
    struct prm *p;
    if (v_->end - v_->begin >= 4)
        return;
    p = &prms[i][v_->end - v_->begin];
    p->vptr = vtbl_prmnumber;
    p->type = 1;
    p->key = key;
    p->value = v;
    *v_->end++ = p;
}

/* the shooting view's Main: its trigger table takes presses and repeats, not MENU, and the wheel */
static void stl_view_main(struct event *e)
{
    long r;
    uint32_t id = e->id;
    int takes = (id >> 16) == 0x1507 || ((id >> 16) == 0x1501 && ((id & 15) == 2 || (id & 15) == 4)
                                         && (id & ~15u) != 0x15010070);
    if (!takes)
        return;
    r = _Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiiiP5Event(1, stl_view[6], 0, 0x11,
        0x22, 0x33, (long)e);
    ret(r);
    if (r != 0x7000 + 0x33)
        st[S_BAD]++;
}

__attribute__((noinline)) static void push(struct event *e)
{
    long r = _ZN22AbstractUtilityManager9pushEventEP5Event((long)aum, (long)e);
    ret(r);
    if (r != 0x5000 + (e->id & 0xff))
        st[S_BAD]++;
    stl_view_main(e);
}

/* InputService::callback_convert: id = code + 2 pressed (+4 repeating), + 1 released */
static void callback_convert(int id, struct iev *ev)
{
    struct event *e;
    uint32_t n = ev->cur == 0 ? 1 : ev->rep ? 4 : 2;
    (void)id;
    if ((ev->code >> 16) == 0x1501)
        key_state[(ev->code >> 4) & 0x1f] = ev->cur;
    e = event_new(ev->code + n, 4, 1);
    add_number(e, 0x1f, ev->ex);
    push(e);
}

/* InputService::callback_dial: id = code, params 0x1a current, 0x1b previous, 0x1f ex_info */
static void callback_dial(int id, struct iev *ev)
{
    struct event *e;
    (void)id;
    if (!ev->cur)
        return;
    e = event_new(ev->code, 4, 1);
    add_number(e, 0x1a, ev->cur);
    add_number(e, 0x1b, ev->prev);
    add_number(e, 0x1f, ev->ex);
    push(e);
}

static const struct keylist keys_main[] = {
    { 0x1f1, 0x15010010, -2 }, { 0x1f1, 0x15010020, -2 }, { 0xa7, 0x15010030, -2 }, { 0x2, 0x15010040, -2 },
    { 0x1f7, 0x15010050, -2 }, { 0x1f0, 0x15010060, -2 }, { 0x1ab, 0x15010070, -2 }, { 0x1ac, 0x15010080, -2 },
    { 0x3, 0x15010090, -2 }, { 0x30, 0x150100a0, -2 }, { 0x1af, 0x150100b0, -2 }, { 0x15, 0x150100c0, -2 },
    { 0x1f8, 0x150100d0, -2 },
};
static const struct keylist keys_wheel[] = { { 0x10000004, 0x15070070, -2 }, { 0x10000003, 0x15070080, -2 } };
static int id_main = -1, id_wheel = -1;

int mock_boot(void)
{
    long r;
    root_view[6] = 101;
    stl_view[6] = 102;
    ret(_ZN9IdSoTable3addEiPKcS1_((long)idso, 101, (long)"viewRoot.so", (long)"ViewRootToInstance"));
    ret(_ZN9IdSoTable3addEiPKcS1_((long)idso, 102, (long)"viewStlRecClassic.so", (long)"ViewStlRecClassicToInstance"));
    ret(_ZN9IdSoTable3addEiPKcS1_((long)idso, 103, (long)"viewGlobalMenu.so", (long)"ViewGlobalMenuToInstance"));
    ret(_ZN9IdSoTable3addEiPKcS1_((long)idso, 201, (long)"modelStill.so", (long)"ModelStillToInstance"));
    /* InputService::toActive */
    if (_ZN10InfraInput11SetCallbackEPiPFviP16_InfraInputEventE((long)infra, (long)&id_main, (long)callback_convert) != 1
        || _ZN10InfraInput15SetEventKeyListEiP18_InfraInputKeyListi((long)infra, id_main, (long)keys_main, 13) != 1
        || _ZN10InfraInput11SetCallbackEPiPFviP16_InfraInputEventE((long)infra, (long)&id_wheel, (long)callback_dial) != 1
        || _ZN10InfraInput15SetEventKeyListEiP18_InfraInputKeyListi((long)infra, id_wheel, (long)keys_wheel, 2) != 1)
        st[S_BAD]++;
    /* the root view opens the shooting view, which loads */
    r = _ZN8ViewBase8openViewEPKci((long)root_view, (long)"view/STL_REC_CLASSIC", 0);
    ret(r);
    if (r != 0x0b00)
        st[S_BAD]++;
    r = _Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiiii(1, 102, 4, -10, -10, -1, 3);
    ret(r);
    if (r != -10 - 30 - 5 + 21)
        st[S_BAD]++;
    r = _Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiii(0, 7, 2, 1, 2, 3);
    ret(r);
    if (r != (1 ^ (2 << 4) ^ (3 << 8)))
        st[S_BAD]++;
    return st[S_BAD];
}

/* a key from uipc, as InfraInput hands it to the registered callback */
void mock_key(uint32_t code, int down, int repeat, uint32_t ex)
{
    struct iev ev = { code, 0, down ? 1 : 0, down ? 0 : 1, ex, repeat };
    cbs[id_main](id_main, &ev);
}

void mock_wheel(int right, int ticks)
{
    struct iev ev = { right ? 0x15070070 : 0x15070080, 0, ticks, 0, 0, 0 };
    cbs[id_wheel](id_wheel, &ev);
}

long mock_status(uint32_t code)
{
    struct iev out;
    long r = _ZN10InfraInput14GetEventStatusEiiP16_InfraInputEvent((long)infra, id_main, code, (long)&out);
    ret(r);
    if (out.code != code || out.cur != r)
        st[S_BAD]++;
    return r;
}

/* events from other producers: timers, and one key-like event made elsewhere */
void mock_noise(int n)
{
    int i, t = 0;
    long r;
    for (i = 0; i <= n; i++, t = t == 2 ? 0 : t + 1) {   /* three timer ids in turn */
        struct event *e = event_new(i < n ? 0x13066001 + t : 0x15010092, 2, 0);
        r = _ZN12EventManager4pushEP5Event((long)evmgr, (long)e);
        ret(r);
        if (r != 0x4000 + st[S_QUEUE])
            st[S_BAD]++;
    }
}

int mock_close(void)
{
    long r = _ZN8ViewBase9closeViewEPKc((long)root_view, (long)"view/STL_REC_CLASSIC");
    ret(r);
    if (r != 0x0c00 + 'S')
        st[S_BAD]++;
    r = _Z17blogEventSequence15BlogViewOrModeli21BlogEventSequenceTypeiiii(1, 102, 6, -10, -10, -1, 0);
    ret(r);
    if (r != -10 - 30 - 5)
        st[S_BAD]++;
    return st[S_BAD];
}

void mock_stats(long *out)
{
    int i;
    for (i = 0; i < S_N; i++)
        out[i] = st[i];
}
