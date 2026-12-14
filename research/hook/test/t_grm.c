/* t_grm.c: drives the mock libObj.so with the hook preloaded (or not) and checks what happened.
 *
 *   t_grm on|off [frame.raw]
 *
 * "on": the hook is preloaded with NEX5N_FRAME_RA set to the mock frame site's return offset, so
 * the frame site must get the overlay and nothing else may change. "off": the hook must leave
 * every bitmap alone (NEX5N_OFF set, no NEX5N_FRAME_RA, or no hook at all). Writes the first
 * frame's buffer (640 x 480, RGBA4444 little-endian) to frame.raw. Exit status = failed checks. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "sonylibc.h"

void *mock_setup(int kind, int w, int h, int fmt, int rowpx, uint16_t fill);
void mock_force_lock_rc(int rc);
void mock_hold_lock(int on);
uint16_t *mock_buffer(void);
void mock_stats(int out[8]);
uint32_t mock_frame_site(void *b);
uint32_t mock_other_site(void *b);

#define FILL 0x0ab0         /* alpha 0, colour bits set: any write by the overlay shows */
#define PHYS 0x859bf000u
enum { PHYSC, LOCKS, LFAIL, UNLOCKS, UERR, TMO, WAITED, WRITERS };

static int checks, failed;

static void check(const char *name, int ok)
{
    checks++;
    if (!ok)
        failed++;
    printf("  %-58s %s\n", name, ok ? "ok" : "FAIL");
}

static int changed(int rowpx, int *in_pad)
{
    uint16_t *b = mock_buffer();
    int x, y, c = 0, pad = 0;
    for (y = 0; y < 480; y++)
        for (x = 0; x < rowpx; x++)
            if (b[y * rowpx + x] != FILL) {
                c++;
                if (x >= 640)
                    pad++;
            }
    if (in_pad)
        *in_pad = pad;
    return c;
}

static void save(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write(fd, mock_buffer(), 640 * 480 * 2) != 640 * 480 * 2)
        printf("  could not write %s\n", path);
    if (fd >= 0)
        close(fd);
}

/* One frame-site call on a fresh bitmap; returns the changed pixel count. */
static int frame(int kind, int w, int h, int fmt, int rowpx, int s[8], uint32_t *phys)
{
    void *b = mock_setup(kind, w, h, fmt, rowpx, FILL);
    *phys = mock_frame_site(b);
    mock_stats(s);
    return changed(rowpx, 0);
}

int main(int argc, char **argv)
{
    int on = argc > 1 && !strcmp(argv[1], "on");
    int s[8], c, pad, i, ok;
    uint32_t phys;
    void *b;

    setvbuf(stdout, NULL, _IONBF, 0);   /* interleave with the hook's stderr log */
    printf("t_grm: expecting the hook %s\n", on ? "ON (frame site drawn)" : "to change nothing");

    printf("1. 640x480 fmt 1: the other call site, then the frame site\n");
    b = mock_setup(0, 640, 480, 1, 640, FILL);
    phys = mock_other_site(b);
    mock_stats(s);
    check("other site: real result passed through", phys == PHYS);
    check("other site: no pixel changed, no lock", changed(640, 0) == 0 && s[LOCKS] == 0 && s[LFAIL] == 0);
    phys = mock_frame_site(b);
    mock_stats(s);
    c = changed(640, 0);
    printf("  frame site: %d pixels changed, locks %d unlocks %d, timeout %d\n", c, s[LOCKS],
           s[UNLOCKS], s[TMO]);
    check("frame site: real result passed through", phys == PHYS);
    if (on) {
        check("frame site: overlay drawn", c > 0);
        check("frame site: one try-lock (timeout 0), one unlock", s[LOCKS] == 1 && s[UNLOCKS] == 1 &&
              s[TMO] == 0 && s[UERR] == 0 && s[WRITERS] == 0);
    } else {
        check("frame site: nothing drawn, no lock", c == 0 && s[LOCKS] == 0 && s[UNLOCKS] == 0);
    }
    if (argc > 2)
        save(argv[2]);

    printf("2. fmt 7\n");
    c = frame(0, 640, 480, 7, 640, s, &phys);
    check(on ? "fmt 7: drawn, lock balanced" : "fmt 7: untouched",
          on ? c > 0 && s[LOCKS] == 1 && s[UNLOCKS] == 1 : c == 0 && s[LOCKS] == 0);

    printf("3. wrong format / size: skipped before any lock\n");
    c = frame(0, 640, 480, 2, 640, s, &phys);
    check("fmt 2 (32-bit): untouched, no lock attempt", c == 0 && s[TMO] == 12345 && phys == PHYS);
    c = frame(0, 720, 480, 1, 720, s, &phys);   /* mock buffer is 720 wide */
    check("720x480: untouched, no lock attempt", c == 0 && s[TMO] == 12345);
    c = frame(0, 640, 240, 1, 640, s, &phys);
    check("640x240: untouched, no lock attempt", c == 0 && s[TMO] == 12345);

    printf("4. row pixels 704 (stride from GRM_bitmapGetRowPixelCount)\n");
    b = mock_setup(0, 640, 480, 1, 704, FILL);
    mock_frame_site(b);
    mock_stats(s);
    c = changed(704, &pad);
    printf("  %d pixels changed, %d in the row padding\n", c, pad);
    check(on ? "stride 704: drawn, padding untouched, lock balanced" : "stride 704: untouched",
          on ? c > 0 && pad == 0 && s[LOCKS] == 1 && s[UNLOCKS] == 1 : c == 0);

    printf("5. lock fails\n");
    b = mock_setup(0, 640, 480, 1, 640, FILL);
    mock_force_lock_rc(-8);
    phys = mock_frame_site(b);
    mock_stats(s);
    check(on ? "forced -8: skipped, no unlock, result intact" : "forced -8: untouched",
          changed(640, 0) == 0 && s[UNLOCKS] == 0 && phys == PHYS && s[LFAIL] == (on ? 1 : 0));
    b = mock_setup(0, 640, 480, 1, 640, FILL);
    mock_hold_lock(1);
    phys = mock_frame_site(b);
    mock_stats(s);
    check(on ? "held by another user: try-lock -8, never waited, skipped" : "held: untouched",
          changed(640, 0) == 0 && s[UNLOCKS] == 0 && s[WAITED] == 0 && s[WRITERS] == 1 &&
          s[LFAIL] == (on ? 1 : 0) && phys == PHYS);
    mock_hold_lock(0);

    printf("6. BitmapFrameBuffer (its GetPhysicalAddress re-enters the hook through the PLT)\n");
    c = frame(1, 640, 480, 1, 640, s, &phys);
    printf("  %d pixels changed, GRM_bitmapGetPhysicalAddress ran %d times, locks %d unlocks %d\n",
           c, s[PHYSC], s[LOCKS], s[UNLOCKS]);
    check("framebuffer: nested call made, real result passed through", s[PHYSC] == 2 && phys == PHYS);
    check(on ? "framebuffer: drawn once, lock balanced" : "framebuffer: untouched",
          on ? c > 0 && s[LOCKS] == 1 && s[UNLOCKS] == 1 && s[WRITERS] == 0 : c == 0 && s[LOCKS] == 0);

    printf("7. 300 frames in a row\n");
    b = mock_setup(0, 640, 480, 1, 640, FILL);
    for (ok = 1, i = 0; i < 300; i++)
        ok &= mock_frame_site(b) == PHYS;
    mock_stats(s);
    printf("  locks %d unlocks %d unlock errors %d\n", s[LOCKS], s[UNLOCKS], s[UERR]);
    check(on ? "300 frames: 300 locks, 300 unlocks" : "300 frames: no locks",
          ok && s[LOCKS] == (on ? 300 : 0) && s[UNLOCKS] == s[LOCKS] && s[UERR] == 0);

    printf("t_grm: %d checks, %d failed\n", checks, failed);
    fflush(stdout);
    return failed;
}
