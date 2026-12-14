/* gotcheck.c: test helper for run.sh step 2d, not part of the probe. Preloaded after the probe
 * into the real im.elf (lazy binding, as on the camera). Its constructor:
 *   1. prints where libObj's jump slots for the twelve point (GOTCHECK_SLOTS="cde960 ...", libObj
 *      offsets of the R_ARM_JUMP_SLOTs from readelf -r): before their first call, at the loader
 *   2. calls Event::Event the way InputService does (libObj 0x2b5d54: blx to the PLT stub's ARM
 *      entry, GOTCHECK_PLT=e2a2c), on a buffer of its own, so the loader binds that slot
 *   3. prints the slot again: "-> libnex5nkeyprobe.so:_ZN5EventC1Emhh" means libObj's own call
 *      went to the probe, and the event came back built by the real constructor */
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

__attribute__((constructor)) static void gotcheck(void)
{
    const char *s = getenv("GOTCHECK_SLOTS"), *plt = getenv("GOTCHECK_PLT");
    Dl_info i;
    void *anchor = dlsym(RTLD_DEFAULT, "ObjStillRecorder_Init");    /* exported by libObj only */
    if (!s || !anchor || !dladdr(anchor, &i))
        return;
    base = (uintptr_t)i.dli_fbase;
    while (*s) {
        char *end;
        unsigned long off = strtoul(s, &end, 16);
        if (end == s)
            break;
        show("before", off);
        for (s = end; *s == ' '; s++)
            ;
    }
    if (plt) {
        uint32_t ev[4] = { 0, 0, 0, 0 };
        long (*f)(long, long, long, long) = (long (*)(long, long, long, long))(base + strtoul(plt, 0, 16));
        long r = f((long)ev, 0x15010092, 4, 1);     /* ARM entry: blx switches state, as libObj's does */
        fprintf(stderr, "gotcheck: Event::Event via libObj's PLT returned %s, id=0x%x dest=%u refcount=%d\n",
                r == (long)ev ? "this" : "something else", ev[1], ev[2] & 0xff, ev[0] ? *(int *)ev[0] : -1);
        show("after", 0xcde960);
    }
}
