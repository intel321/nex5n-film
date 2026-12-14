/* gotcheck.c: test helper for run.sh step 2d, not part of the probe. Preloaded after the probe
 * into the real im.elf (lazy binding, as on the camera). Its constructor:
 *   1. prints where libObj's jump slots for the seven libObj candidates point (GOTCHECK_SLOTS,
 *      libObj offsets of the R_ARM_JUMP_SLOTs from readelf -r): before their first call, at the
 *      loader's stub
 *   2. builds a ParamList {0x1ed: 0x11} (ISO 400) with libObj's own operator new, ParamList and
 *      PrmNumber constructors and ParamList::add, the way a menu does
 *   3. calls createRequestModelExecuteEvent(0, 0xb, 0x1200b03f, list) through libObj's PLT entry
 *      (GOTCHECK_PLT=e2e9c, ARM state: where requestModelExecute's veneer at 0x524f04 and
 *      FUN_113484's blx go), so the loader binds that slot
 *   4. prints the real event (id, dest, queue byte, parameters) and the slot again:
 *      "-> libnex5nsetprobe.so:_ZN22..." means libObj's own call went to the probe */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "sonylibc.h"

static uintptr_t base;

static void show(const char *what, unsigned long off)
{
    Dl_info i;
    uintptr_t v = *(const uintptr_t *)(base + off);
    const char *f = "?", *b, *s = "?";
    if (dladdr((void *)v, &i)) {
        f = i.dli_fname ? i.dli_fname : "?";
        s = i.dli_sname ? i.dli_sname : "?";
    }
    for (b = f; *f; f++)
        if (*f == '/')
            b = f + 1;
    fprintf(stderr, "gotcheck: %s libObj+0x%lx -> %s:%s\n", what, off, b, s);
}

typedef long (*fn1)(long);
typedef long (*fn2)(long, long);
typedef long (*fn3)(long, long, long);
typedef long (*fn4)(long, long, long, long);

__attribute__((constructor)) static void gotcheck(void)
{
    const char *s = getenv("GOTCHECK_SLOTS"), *plt = getenv("GOTCHECK_PLT");
    Dl_info i;
    void *anchor = dlsym(RTLD_DEFAULT, "ObjStillRecorder_Init");    /* exported by libObj only */
    fn1 opnew = (fn1)dlsym(RTLD_DEFAULT, "_Znwj");
    fn1 list_ctor = (fn1)dlsym(RTLD_DEFAULT, "_ZN9ParamListC1Ev");
    fn2 num_ctor = (fn2)dlsym(RTLD_DEFAULT, "_ZN9PrmNumberC1Ei");
    fn3 list_add = (fn3)dlsym(RTLD_DEFAULT, "_ZN9ParamList3addEmP9ParamBase");
    unsigned long slot0 = 0;
    if (!s || !anchor || !dladdr(anchor, &i))
        return;
    base = (uintptr_t)i.dli_fbase;
    while (*s) {
        char *end;
        unsigned long off = strtoul(s, &end, 16);
        if (end == s)
            break;
        if (!slot0)
            slot0 = off;
        show("before", off);
        for (s = end; *s == ' '; s++)
            ;
    }
    if (plt && opnew && list_ctor && num_ctor && list_add) {
        fn4 mkev = (fn4)(base + strtoul(plt, 0, 16));  /* ARM entry: blx switches state, as libObj's does */
        long pl = list_ctor(opnew(8)), prm = num_ctor(opnew(0x10), 0x11), ev;
        const uint32_t *e, *v;
        unsigned k;
        list_add(pl, 0x1ed, prm);
        ev = mkev(0, 0xb, 0x1200b03f, pl);
        e = (const uint32_t *)ev;
        fprintf(stderr, "gotcheck: createRequestModelExecuteEvent via libObj's PLT: id=0x%x dest=%u queue=%u"
                " refcount=%d list=%s\n", e[1], e[2] & 0xff, (e[2] >> 8) & 0xff, e[0] ? *(int *)e[0] : -1,
                e[3] == (uint32_t)pl ? "ours" : "another");
        v = (const uint32_t *)*(const uint32_t *)e[3];
        for (k = v[0]; k < v[1]; k += 4) {
            const uint32_t *p = *(const uint32_t **)k;
            fprintf(stderr, "gotcheck:   param key=0x%x type=%u value=0x%x\n", p[2], p[1], p[3]);
        }
        show("after", slot0);
    }
}
