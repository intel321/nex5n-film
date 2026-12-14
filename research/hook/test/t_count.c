/* t_count.c: the frame counter. Drives the mock's photo-written callback with the hook preloaded
 * (or not) and checks that every call is forwarded unchanged.
 *
 *   t_count step...
 *     PATH          a photo written to PATH            !PATH   the same, with an error
 *     u:PATH        PATH in UTF-16                     -       a callback with no path
 *     frames:N      N frame-site calls on a fresh bitmap (the hook re-reads the roll file every 64
 *                   drawn frames, and takes one NEX5N_TEST_KEYS key after each)
 *     write:TEXT    TEXT + newline into $NEX5N_ROLL (a roll changed from service mode)
 *     many:N:FIRST  N photos, ms:/DCIM/104MSDCF/DSC0FIRST.JPG onwards
 *     key:HEX       a key event through pushEvent (e.g. key:150100d2, DELETE press)
 * Prints "t_count: keys forwarded: ID ... | dropped N" at the end.
 *     dump:FILE     the last frame (640 x 480 RGBA4444) into FILE
 *     stress:N:FIRST  N photos (JPG + ARW each, ms:/DCIM/105MSDCF/DSC0FIRST.* onwards), one per
 *                   frame, while a second thread draws frames as fast as it can (so it takes the
 *                   test keys, and loads rolls while photos are being counted)
 * Exit status = wrong results. The test runner checks the roll file and the hook's log. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "sonylibc.h"

void *mock_setup(int kind, int w, int h, int fmt, int rowpx, uint16_t fill);
uint32_t mock_frame_site(void *b);
uint16_t *mock_buffer(void);

int sched_yield(void);

/* A second thread for stress:, by a raw clone: Sony's pthread_create clones without CLONE_THREAD,
 * which qemu-user refuses (EINVAL). The thread shares everything, TLS included (errno races are
 * harmless here), runs fn on its own stack and exits; the caller waits for stress_done. */
static char stress_stack[64 * 1024] __attribute__((aligned(16)));
static void *volatile stress_b;
static volatile int stress_stop, stress_done, stress_frames, stress_bad;

int spawn(void (*fn)(void), void *stack_top);
__asm__(
    "    .text\n"
    "    .arm\n"
    "    .global spawn\n"
    "    .type spawn, %function\n"
    "spawn:\n"
    "    push  {r4, r7, lr}\n"
    "    mov   r4, r0\n"
    "    ldr   r0, =0x50f00\n"          /* CLONE_VM|FS|FILES|SIGHAND|THREAD|SYSVSEM */
    "    mov   r2, #0\n"
    "    mov   r3, #0\n"
    "    mov   r7, #120\n"              /* clone(flags, newsp, ptid, tls, ctid) */
    "    svc   0\n"
    "    cmp   r0, #0\n"
    "    bne   1f\n"
    "    blx   r4\n"                    /* the child, on its own stack */
    "    mov   r0, #0\n"
    "    mov   r7, #1\n"                /* exit: this thread only */
    "    svc   0\n"
    "1:  pop   {r4, r7, pc}\n"
    "    .ltorg\n");

static void stress_draw(void)
{
    while (!stress_stop) {
        if (mock_frame_site(stress_b) != 0x859bf000u)
            stress_bad++;
        stress_frames++;
    }
    __sync_synchronize();
    stress_done = 1;
}
long mock_photo_done(const char *path, int err);
int mock_photo_calls(void);
void mock_key(unsigned id);
void mock_key_report(char *buf, int cap);
void mock_requests(char *buf, int cap);
int mock_key_dropped(void);

int main(int argc, char **argv)
{
    static char wide[256];
    int i, bad = 0, calls = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strncmp(a, "frames:", 7)) {
            int n = atoi(a + 7), k;
            void *b = mock_setup(0, 640, 480, 1, 640, 0x0ab0);
            for (k = 0; k < n; k++)
                if (mock_frame_site(b) != 0x859bf000u)
                    bad++;
        } else if (!strncmp(a, "key:", 4)) {
            mock_key((unsigned)strtoul(a + 4, 0, 16));
        } else if (!strncmp(a, "many:", 5)) {
            int n = atoi(a + 5), first = atoi(strchr(a + 5, ':') + 1), k;
            char path[40];
            for (k = 0; k < n; k++) {
                snprintf(path, sizeof path, "ms:/DCIM/104MSDCF/DSC%05d.JPG", first + k);
                if (mock_photo_done(path, 0) != 0x3333)
                    bad++;
                calls++;
            }
        } else if (!strncmp(a, "stress:", 7)) {
            int n = atoi(a + 7), first = atoi(strchr(a + 7, ':') + 1), k, rc;
            char path[40];
            stress_b = mock_setup(0, 640, 480, 1, 640, 0x0ab0);
            stress_stop = stress_done = 0;
            rc = spawn(stress_draw, stress_stack + sizeof stress_stack);
            if (rc < 0) {
                printf("t_count: clone failed (%d)\n", rc);
                bad++;
                continue;
            }
            while (!stress_frames)
                sched_yield();              /* the frames have started */
            for (k = 0; k < n; k++) {
                snprintf(path, sizeof path, "ms:/DCIM/105MSDCF/DSC%05d.JPG", first + k);
                bad += mock_photo_done(path, 0) != 0x3333;
                snprintf(path, sizeof path, "ms:/DCIM/105MSDCF/DSC%05d.ARW", first + k);
                bad += mock_photo_done(path, 0) != 0x3333;
                calls += 2;
                rc = stress_frames;
                while (stress_frames == rc)
                    sched_yield();          /* one photo a frame, so the two overlap */
            }
            stress_stop = 1;
            while (!stress_done)
                sched_yield();
            bad += stress_bad;
            printf("t_count: stress: %d photos (x2 files) while %d frames were drawn\n", n, stress_frames);
        } else if (!strncmp(a, "dump:", 5)) {
            int fd = open(a + 5, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0 || write(fd, mock_buffer(), 640 * 480 * 2) != 640 * 480 * 2)
                bad++;
            if (fd >= 0)
                close(fd);
        } else if (!strncmp(a, "write:", 6)) {
            const char *p = getenv("NEX5N_ROLL");
            int fd = p ? open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644) : -1;
            if (fd < 0 || write(fd, a + 6, strlen(a + 6)) < 0 || write(fd, "\n", 1) != 1)
                bad++;
            if (fd >= 0)
                close(fd);
        } else {
            const char *path = a;
            int err = 0, k;
            if (a[0] == '!')
                err = 1, path = a + 1;
            if (!strncmp(path, "u:", 2)) {
                memset(wide, 0, sizeof wide);
                for (k = 0; path[2 + k] && k < 120; k++)
                    wide[2 * k] = path[2 + k];
                path = wide;
            } else if (!strcmp(path, "-")) {
                path = 0;
            }
            if (mock_photo_done(path, err) != 0x3333)
                bad++;
            calls++;
        }
    }
    {
        static char kb[800];
        mock_key_report(kb, sizeof kb);
        printf("t_count: keys forwarded: %s| dropped %d\n", kb, mock_key_dropped());
        mock_requests(kb, sizeof kb);
        if (kb[0])
            printf("t_count: requests: %s\n", kb);
        if (kb[0] == '!')
            bad++;
    }
    printf("t_count: %d photo callbacks, %d reached the real one, %d wrong results\n", calls,
           mock_photo_calls(), bad);
    return bad + (mock_photo_calls() != calls);
}
