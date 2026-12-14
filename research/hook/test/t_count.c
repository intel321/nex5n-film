/* t_count.c: the frame counter. Drives the mock's photo-written callback with the hook preloaded
 * (or not) and checks that every call is forwarded unchanged.
 *
 *   t_count step...
 *     PATH          a photo written to PATH            !PATH   the same, with an error
 *     u:PATH        PATH in UTF-16                     -       a callback with no path
 *     frames:N      N frame-site calls (the hook re-reads the roll file every 512 drawn frames)
 *     write:TEXT    TEXT + newline into $NEX5N_ROLL (a roll changed from service mode)
 *     many:N:FIRST  N photos, ms:/DCIM/104MSDCF/DSC0FIRST.JPG onwards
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
long mock_photo_done(const char *path, int err);
int mock_photo_calls(void);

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
        } else if (!strncmp(a, "many:", 5)) {
            int n = atoi(a + 5), first = atoi(strchr(a + 5, ':') + 1), k;
            char path[40];
            for (k = 0; k < n; k++) {
                snprintf(path, sizeof path, "ms:/DCIM/104MSDCF/DSC%05d.JPG", first + k);
                if (mock_photo_done(path, 0) != 0x3333)
                    bad++;
                calls++;
            }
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
    printf("t_count: %d photo callbacks, %d reached the real one, %d wrong results\n", calls,
           mock_photo_calls(), bad);
    return bad + (mock_photo_calls() != calls);
}
