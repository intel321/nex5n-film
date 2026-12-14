/* mock_obj.c: a stand-in libObj.so for testing the probe (research/hook/probe/test/run.sh).
 *
 * Calls the mock libmpr's functions through its PLT, the way libObj's ObjStillRecorder does for a
 * photo (ObjStillRecorder::RecordStill: SetExifInfo(true), WriteStill with a 0x40-byte
 * WriteStillParam whose pRetAccessPath points at a buffer that outlives the call, SetExifInfo(false)).
 * Exports ObjStillRecorder_Init, which the probe uses to find libObj's base. */
#include <stdint.h>

long _ZN5MprIf10WriteStillEPNS_15WriteStillParamEPN3MPR9StillInfoEm(long, long, long, long);
long _ZN5MprIf15FlushWriteStillEPNS_20FlushWriteStillParamE(long, long);
long _ZN5MprIf11EncodeStillEPNS_16EncodeStillParamE(long, long);
long _ZN5MprIf21SetRemainCaptureCountEmm(long, long, long);
long _ZN5MprIf19ReserveEntryNumbersEmmPN3MPR11EntryNumberE(long, long, long, long);
long _ZN5MprIf11SetExifInfoEbPN3MPR10BufferAreaE(long, long, long);

static char access_path[0x65];      /* like ObjStillRecorder's member buffer (this + 0x20) */
static uint32_t still_info[64];
static uint32_t exif_area[4];

int ObjStillRecorder_Init(void)
{
    return 0;
}

/* one photo; returns the number of wrong return values seen */
int mock_shot(int i)
{
    unsigned char p[0x40];
    int k, bad = 0;
    for (k = 0; k < (int)sizeof p; k++)
        p[k] = 0;
    *(uint16_t *)(p + 2) = 2026;            /* captureDate 2026-12-13 15:42:0i */
    p[4] = 12; p[5] = 13; p[6] = 15; p[7] = 42; p[8] = i;
    *(uint32_t *)(p + 0x10) = 1;            /* burstCount */
    *(uint32_t *)(p + 0x14) = 1;            /* totalBurstCount */
    *(uint32_t *)(p + 0x18) = 0x81;         /* mmgrId */
    p[0x28] = 1; p[0x2a] = 1;               /* bWriteMain, bWriteThumbnail */
    *(char **)(p + 0x2c) = access_path;     /* pRetAccessPath */
    *(uint32_t *)(p + 0x30) = 0x65;
    if (_ZN5MprIf11SetExifInfoEbPN3MPR10BufferAreaE(0x7000, 1, (long)exif_area) != 0x77)
        bad++;
    if (_ZN5MprIf10WriteStillEPNS_15WriteStillParamEPN3MPR9StillInfoEm(0x7000, (long)p, (long)still_info, 1) != 0x2201)
        bad++;
    if (_ZN5MprIf11SetExifInfoEbPN3MPR10BufferAreaE(0x7000, 0, 0) != 0x66)
        bad++;
    return bad;
}

int mock_misc(void)
{
    uint32_t fp[2] = { 0x81, 1 }, ep[4] = { 0 }, out[2] = { 0, 0 };
    int bad = 0;
    if (_ZN5MprIf15FlushWriteStillEPNS_20FlushWriteStillParamE(0x7000, (long)fp) != 0x4444)
        bad++;
    if (_ZN5MprIf11EncodeStillEPNS_16EncodeStillParamE(0x7000, (long)ep) != 0x5555)
        bad++;
    if (_ZN5MprIf21SetRemainCaptureCountEmm(0x7000, 0x81, 245) != 0x81 + 245)
        bad++;
    if (_ZN5MprIf19ReserveEntryNumbersEmmPN3MPR11EntryNumberE(0x7000, 0x81, 3, (long)out) != 0x81 * 16 + 3
        || out[0] != 100 || out[1] != 1234)
        bad++;
    return bad;
}
