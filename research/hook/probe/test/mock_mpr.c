/* mock_mpr.c: a stand-in libmpr.so for testing the probe (research/hook/probe/test/run.sh).
 *
 * Exports the eight probed functions under libmpr's mangled names (C++ members take `this`
 * first). Like the real one, MprIf::WriteStill calls MprIfLog::WriteStill through this library's
 * own PLT, and the write's completion calls MprMonCtrl::ConPutWriteStill through the PLT too
 * (mock_mpr_complete, standing in for FeaCore's callback thread). Each function records its
 * arguments and returns a distinct value, so the test can check the probe forwards exactly. */
#include <stdint.h>

#define N_ST 16
static long st[N_ST];       /* call counts and last arguments, see mock_mpr_stats() */
enum { S_WRITE, S_LOGW, S_DONE, S_FLUSH, S_ENCODE, S_REMAIN, S_RESERVE, S_EXIF,
       S_LASTSELF, S_LASTINFO, S_LASTN, S_LOGPARAM, S_DONEPATH, S_REMAINARGS, S_EXIFON, S_BAD };
static char *pending;

static void put_path(char *d, int no)
{
    const char *pre = "B:\\DCIM\\100MSDCF\\DSC0";
    int i = 0, k;
    while (*pre)
        d[i++] = *pre++;
    for (k = 1000; k; k /= 10)
        d[i++] = '0' + (no / k) % 10;
    d[i++] = '.'; d[i++] = 'J'; d[i++] = 'P'; d[i++] = 'G'; d[i] = 0;
}

long _ZN8MprIfLog10WriteStillEPN5MprIf15WriteStillParamE(long param)
{
    st[S_LOGW]++;
    st[S_LOGPARAM] = param;
    return 0x1111;
}

long _ZN5MprIf10WriteStillEPNS_15WriteStillParamEPN3MPR9StillInfoEm(long self, long param, long info, long n)
{
    st[S_WRITE]++;
    st[S_LASTSELF] = self;
    st[S_LASTINFO] = info;
    st[S_LASTN] = n;
    if (_ZN8MprIfLog10WriteStillEPN5MprIf15WriteStillParamE(param) != 0x1111)   /* via the PLT */
        st[S_BAD]++;
    pending = *(char **)(param + 0x2c);     /* pRetAccessPath: filled when the write completes */
    return 0x2200 + n;
}

long _ZNK10MprMonCtrl16ConPutWriteStillEPN5MprIf13Cb_WriteStillE(long self, long cb)
{
    st[S_DONE]++;
    st[S_DONEPATH] = ((long *)cb)[8];
    if (self != 0x5000)
        st[S_BAD]++;
    return 0x3333;
}

/* the write finished: fill the access path, then report it as FeaCore's callback does */
long mock_mpr_complete(int no)
{
    long cb[9] = { 0, 0, 0, 0x10064, no, 0, 0, 0, 0 };
    if (pending)
        put_path(pending, no);
    cb[8] = (long)pending;
    return _ZNK10MprMonCtrl16ConPutWriteStillEPN5MprIf13Cb_WriteStillE(0x5000, (long)cb);
}

long _ZN5MprIf15FlushWriteStillEPNS_20FlushWriteStillParamE(long self, long p)
{
    st[S_FLUSH]++;
    return p ? 0x4444 : -1;
}

long _ZN5MprIf11EncodeStillEPNS_16EncodeStillParamE(long self, long p)
{
    st[S_ENCODE]++;
    return p ? 0x5555 : -1;
}

long _ZN5MprIf21SetRemainCaptureCountEmm(long self, long a, long b)
{
    st[S_REMAIN]++;
    st[S_REMAINARGS] = a * 1000 + b;
    return a + b;
}

long _ZN5MprIf19ReserveEntryNumbersEmmPN3MPR11EntryNumberE(long self, long a, long b, long out)
{
    st[S_RESERVE]++;
    if (out) {
        ((uint32_t *)out)[0] = 100;
        ((uint32_t *)out)[1] = 1234;
    }
    return a * 16 + b;
}

long _ZN5MprIf11SetExifInfoEbPN3MPR10BufferAreaE(long self, long on, long area)
{
    st[S_EXIF]++;
    st[S_EXIFON] += on & 0xff;
    return (on & 0xff) ? 0x77 : 0x66;
}

void mock_mpr_stats(long *out)
{
    int i;
    for (i = 0; i < N_ST; i++)
        out[i] = st[i];
}
