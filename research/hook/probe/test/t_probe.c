/* t_probe.c: takes N "photos" through the mock libObj.so / libmpr.so, with or without the probe
 * preloaded, and checks that every real function ran once per call with its arguments and return
 * value intact (the probe must be invisible).   t_probe [photos]   Exit status = failed checks. */
#include <stdio.h>
#include <stdlib.h>
#include "sonylibc.h"

int mock_shot(int i);
int mock_misc(void);
long mock_mpr_complete(int no);
void mock_mpr_stats(long *out);
enum { S_WRITE, S_LOGW, S_DONE, S_FLUSH, S_ENCODE, S_REMAIN, S_RESERVE, S_EXIF,
       S_LASTSELF, S_LASTINFO, S_LASTN, S_LOGPARAM, S_DONEPATH, S_REMAINARGS, S_EXIFON, S_BAD };

static int checks, failed;

static void check(const char *name, long got, long want)
{
    checks++;
    if (got != want)
        failed++;
    printf("  %-44s %ld (want %ld) %s\n", name, got, want, got == want ? "ok" : "FAIL");
}

int main(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 3, i, bad = 0, done_bad = 0;
    long s[16];
    for (i = 1; i <= n; i++) {
        bad += mock_shot(i);
        if (mock_mpr_complete(1000 + i) != 0x3333)
            done_bad++;
    }
    bad += mock_misc();
    mock_mpr_stats(s);
    printf("t_probe: %d photos\n", n);
    check("wrong return values seen by mock libObj", bad, 0);
    check("wrong ConPutWriteStill return values", done_bad, 0);
    check("real MprIf::WriteStill calls", s[S_WRITE], n);
    check("real MprIfLog::WriteStill calls (PLT)", s[S_LOGW], n);
    check("real ConPutWriteStill calls (PLT)", s[S_DONE], n);
    check("real SetExifInfo calls", s[S_EXIF], 2 * n);
    check("  of which on=true", s[S_EXIFON], n);
    check("real FlushWriteStill calls", s[S_FLUSH], 1);
    check("real EncodeStill calls", s[S_ENCODE], 1);
    check("real SetRemainCaptureCount calls", s[S_REMAIN], 1);
    check("  its arguments (mmgr*1000+count)", s[S_REMAINARGS], 0x81 * 1000 + 245);
    check("real ReserveEntryNumbers calls", s[S_RESERVE], 1);
    check("WriteStill's this", s[S_LASTSELF], 0x7000);
    check("WriteStill's n", s[S_LASTN], 1);
    check("WriteStill's StillInfo non-null", s[S_LASTINFO] != 0, 1);
    check("MprIfLog::WriteStill got WriteStill's param", s[S_LOGPARAM] != 0, 1);
    check("mock-internal mismatches", s[S_BAD], 0);
    printf("t_probe: %d checks, %d failed\n", checks, failed);
    return failed;
}
