/* t_set.c: plays Sony's ISO, white balance and Creative Style menus against the mock libObj.so,
 * with or without the settings probe preloaded, and checks that every real function ran once per
 * call with its arguments and return values intact (the probe must be invisible). Prints checksums
 * of every argument the real functions saw, of the queued event ids in order, and of the return
 * values; run.sh compares the output with and without the probe.
 *   t_set [extra requests [commands, default 70]]   Exit status = failed checks.
 * The values are the menus' (README.md): ISO cmd 0x3f {0x1ed: code}, 0x11 = ISO 400; WB cmd 0x12
 * {0x136: mode, 0x139/0x13c: shift, 0x13f: K / 100}, mode 0xe = C.Temp; Creative Style cmd 0x26
 * {0x17f: style, 0x182/0x185/0x188: contrast, saturation, sharpness}, style 6 = B/W. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "sonylibc.h"

long _ZN8ViewBase19requestModelExecuteEPKcmP9ParamList(long self, long model, long cmd, long pl);
long _ZN8ViewBase12getModelInfoEPKciP9ParamListPKS2_(long self, long model, long info, long out, long in);
long _ZN13BackupManager10Bkup_WriteEiPKv(long id, long data);
long _ZN13BackupManager9Bkup_ReadEiPv(long id, long data);
long mock_view(int i, int id);
int mock_boot(int n);
void mock_busy(int b);
int32_t mock_state(int key);
void mock_ret(long v);
void mock_stats(long *out);
enum { S_REQ, S_MKEV, S_APPEX, S_QUEUE, S_INFO, S_BKW, S_BKR, S_BACKUP, S_APPLIED, S_BOUNCE, S_BAD,
       S_ARGSUM, S_QSUM, S_RETSUM, S_N };

struct prm { const void *vptr; uint32_t type, key; int32_t value; };
struct vec { struct prm **begin, **end, **cap; };
struct plist { struct vec *v; int *ref; };

static const char vtbl[8];
static struct prm prms[16][16];
static struct prm *slots[16][16];
static struct vec vecs[16];
static struct plist lists[16];
static int refs[16];
static unsigned next_list;

static int checks, failed, bad;

static void check(const char *name, long got, long want)
{
    checks++;
    if (got != want)
        failed++;
    printf("  %-44s %ld (want %ld) %s\n", name, got, want, got == want ? "ok" : "FAIL");
}

/* a ParamList of n PrmNumbers: list(n, key, value, key, value...) */
static long list(int n, ...)
{
    unsigned l = next_list++ % 16;
    va_list a;
    int i;
    va_start(a, n);
    vecs[l].begin = vecs[l].end = slots[l];
    vecs[l].cap = slots[l] + 16;
    for (i = 0; i < n; i++) {
        struct prm *p = &prms[l][i];
        p->vptr = vtbl;
        p->type = 1;
        p->key = va_arg(a, uint32_t);
        p->value = va_arg(a, int32_t);
        *vecs[l].end++ = p;
    }
    va_end(a);
    refs[l] = 1;
    lists[l].v = &vecs[l];
    lists[l].ref = &refs[l];
    return (long)&lists[l];
}

static long req(long view, const char *model, long cmd, long pl)
{
    long r = _ZN8ViewBase19requestModelExecuteEPKcmP9ParamList(view, (long)model, cmd, pl);
    mock_ret(r);
    if (r != 0x1000 + cmd)
        bad++;
    return r;
}

static long out_list(void)
{
    static struct prm *s[8];
    static struct vec v;
    static int ref = 1;
    static struct plist l;
    v.begin = v.end = s;
    v.cap = s + 8;
    l.v = &v;
    l.ref = &ref;
    return (long)&l;
}

static int32_t out_value(long out, int i)
{
    const struct vec *v = ((const struct plist *)out)->v;
    return v->begin + i < v->end ? v->begin[i]->value : -12345;
}

static long info(long view, const char *model, long key, long out, long in)
{
    long r = _ZN8ViewBase12getModelInfoEPKciP9ParamListPKS2_(view, (long)model, key, out, in);
    mock_ret(r);
    return r;
}

static void poll_iso(long view, int n, long out)
{
    int i;
    for (i = 0; i < n; i++)
        info(view, "model/CAMERA", 0x1ed, out, 0);
}

int main(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 0, ncmd = argc > 2 ? atoi(argv[2]) : 70, i;
    long iso, wb, cs, shoot, out = out_list(), in0, in1, r;
    int32_t v, seen_iso400, seen_auto, seen_3200, rb1, rb2, seen_in;
    long s[S_N];

    bad = mock_boot(200);
    iso = mock_view(0, 21);         /* CAMERA_ISO_GAIN */
    wb = mock_view(1, 40);          /* CAMERA_WB */
    cs = mock_view(2, 66);          /* CAMERA_CREATIVE_STYLE */
    shoot = mock_view(3, 102);      /* a shooting view */

    /* the ISO menu: polls (idle), then ISO 400, AUTO, 3200 */
    in0 = list(1, 0x99, 0);
    for (i = 0; i < 100; i++)
        info(iso, "model/INH_WRAPPER", 0x103, out, in0);
    poll_iso(iso, 100, out);
    req(iso, "model/CAMERA", 0x3f, list(1, 0x1ed, 0x11));
    poll_iso(iso, 5, out);
    seen_iso400 = out_value(out, 0);
    req(iso, "model/CAMERA", 0x3f, list(3, 0x1ed, 0, 0x1ee, 0, 0x1ef, 0));
    poll_iso(iso, 5, out);
    seen_auto = out_value(out, 0);
    req(iso, "model/CAMERA", 0x3f, list(1, 0x1ed, 0x1a));
    poll_iso(iso, 5, out);
    seen_3200 = out_value(out, 0);

    /* the WB menu: reads its backup, Daylight, C.Temp 3200 K, 5500 K, 5500 K with a shift, AWB,
     * then writes its backup at close (one id needs Bkup_Write's second try) */
    r = _ZN13BackupManager9Bkup_ReadEiPv(0x1070684, (long)&v);
    mock_ret(r);
    rb1 = v;
    req(wb, "model/CAMERA", 0x12, list(1, 0x136, 2));
    req(wb, "model/CAMERA", 0x12, list(2, 0x136, 0xe, 0x13f, 32));
    req(wb, "model/CAMERA", 0x12, list(2, 0x136, 0xe, 0x13f, 55));
    req(wb, "model/CAMERA", 0x12, list(4, 0x136, 0xe, 0x139, 2, 0x13c, -3, 0x13f, 55));
    req(wb, "model/CAMERA", 0x12, list(1, 0x136, 1));
    v = 55;
    mock_ret(_ZN13BackupManager10Bkup_WriteEiPKv(0x1070684, (long)&v));
    v = 7;
    mock_ret(_ZN13BackupManager10Bkup_WriteEiPKv(0x1070699, (long)&v));
    r = _ZN13BackupManager9Bkup_ReadEiPv(0x1070684, (long)&v);
    mock_ret(r);
    rb2 = v;

    /* Creative Style: B/W, then Standard with contrast +1, saturation +1, sharpness -1 */
    req(cs, "model/CAMERA", 0x26, list(4, 0x17f, 6, 0x182, 0, 0x185, 0, 0x188, 0));
    req(cs, "model/CAMERA", 0x26, list(4, 0x17f, 1, 0x182, 1, 0x185, 1, 0x188, -1));

    /* a busy model hands the request back; another model, no list */
    mock_busy(1);
    req(iso, "model/CAMERA", 0x3f, list(1, 0x1ed, 0x14));
    mock_busy(0);
    req(shoot, "model/STILL_REC", 5, 0);

    /* getModelInfo's fifth argument (on the stack) changes the answer */
    in1 = list(1, 0x99, 3);
    r = info(iso, "model/CAMERA", 0x1ed, out, in1);
    seen_in = out_value(out, 1);        /* now: the mock's parameter pool is reused */

    for (i = 0; i < n; i++)
        req(iso, "model/CAMERA", 0x100 + i % ncmd, list(1, 0x1ed, i));
    mock_stats(s);

    printf("t_set: %d extra requests, %d commands\n", n, ncmd);
    check("wrong values seen by callers", bad, 0);
    check("mock-internal mismatches", s[S_BAD], 0);
    check("real requestModelExecute calls", s[S_REQ], 12 + n);
    check("real createRequestModelExecuteEvent calls", s[S_MKEV], 12 + n);
    check("real requestApplicationExecute calls", s[S_APPEX], 12 + n);
    check("real EventManager::push calls", s[S_QUEUE], 400 + 12 + n + 1);
    check("real getModelInfo calls", s[S_INFO], 216);
    check("real Bkup_Write calls", s[S_BKW], 2);
    check("real Bkup_Read calls", s[S_BKR], 42);
    check("real Backup_write calls", s[S_BACKUP], 6);
    check("model: commands applied", s[S_APPLIED], 10);
    check("model: requests handed back (busy)", s[S_BOUNCE], 1);
    check("  ISO after 400 (code)", seen_iso400, 0x11);
    check("  ISO after AUTO", seen_auto, 0);
    check("  ISO after 3200", seen_3200, 0x1a);
    check("  ISO at the end (busy request not applied)", mock_state(0x1ed), 0x1a);
    check("  WB mode at the end (AWB)", mock_state(0x136), 1);
    check("  WB colour temperature (K / 100)", mock_state(0x13f), 55);
    check("  WB shift", mock_state(0x139) * 100 + mock_state(0x13c), 200 - 3);
    check("  Creative Style at the end (Standard)", mock_state(0x17f), 1);
    check("  sharpness", mock_state(0x188), -1);
    check("  backup read before / after Bkup_Write", rb1 * 1000 + rb2, 4 * 1000 + 55);
    check("  getModelInfo with an input list (rc)", r, 4);
    check("  ... and its output", seen_in, 3);
    printf("t_set: argsum=%08lx queue=%08lx returns=%08lx\n", (unsigned long)s[S_ARGSUM],
           (unsigned long)s[S_QSUM], (unsigned long)s[S_RETSUM]);
    printf("t_set: %d checks, %d failed\n", checks, failed);
    return failed;
}
