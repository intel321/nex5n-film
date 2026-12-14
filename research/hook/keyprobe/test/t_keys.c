/* t_keys.c: presses keys through the mock libObj.so, with or without the key probe preloaded, and
 * checks that every real function ran once per call with its arguments and return values intact
 * (the probe must be invisible). Prints checksums of every argument the real functions saw, of the
 * queued event ids in order, and of the return values the callers saw; run.sh compares the output
 * with and without the probe.   t_keys [extra LEFT presses]   Exit status = failed checks. */
#include <stdio.h>
#include <stdlib.h>
#include "sonylibc.h"

int mock_boot(void);
void mock_key(unsigned code, int down, int repeat, unsigned ex);
void mock_wheel(int right, int ticks);
long mock_status(unsigned code);
void mock_noise(int n);
int mock_close(void);
void mock_stats(long *out);
enum { S_EVENT, S_PUSH, S_QUEUE, S_SETCB, S_KEYLIST, S_STATUS, S_BLOGEV, S_BLOG7, S_BLOG6, S_OPEN,
       S_CLOSE, S_IDSO, S_BAD, S_ARGSUM, S_QSUM, S_RETSUM, S_N };

static int checks, failed;

static void check(const char *name, long got, long want)
{
    checks++;
    if (got != want)
        failed++;
    printf("  %-40s %ld (want %ld) %s\n", name, got, want, got == want ? "ok" : "FAIL");
}

static void press(unsigned code, unsigned ex)
{
    mock_key(code, 1, 0, ex);
    mock_key(code, 0, 0, ex);
}

int main(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 0, i, bad;
    long s[S_N], held, after;
    bad = mock_boot();
    mock_key(0x15010090, 1, 0, 0);          /* UP: press, 10 repeats, release */
    held = mock_status(0x15010090);
    for (i = 0; i < 10; i++)
        mock_key(0x15010090, 1, 1, 0);
    mock_key(0x15010090, 0, 0, 0);
    after = mock_status(0x15010090);
    press(0x15010080, 0);                   /* ENTER */
    press(0x150100d0, 0x5);                 /* DELETE, ex_info 5 */
    press(0x15010070, 0);                   /* MENU: the shooting view doesn't take it */
    mock_wheel(1, 1);
    mock_wheel(1, 2);
    mock_wheel(0, 1);
    mock_noise(50);
    for (i = 0; i < n; i++)
        press(0x150100c0, i);               /* LEFT */
    bad += mock_close();
    mock_stats(s);

    printf("t_keys: %d extra presses\n", n);
    check("wrong values seen by mock callers", bad, 0);
    check("mock-internal mismatches", s[S_BAD], 0);
    check("real Event::Event calls", s[S_EVENT], 21 + 2 * n + 51);
    check("real pushEvent calls (key events)", s[S_PUSH], 21 + 2 * n);
    check("real EventManager::push calls", s[S_QUEUE], 21 + 2 * n + 51);
    check("real SetCallback calls", s[S_SETCB], 2);
    check("real SetEventKeyList calls", s[S_KEYLIST], 2);
    check("real GetEventStatus calls", s[S_STATUS], 2);
    check("  UP held: status", held, 1);
    check("  UP released: status", after, 0);
    check("real blog(Event*) calls (view took it)", s[S_BLOGEV], 16 + n);
    check("real blog(7 ints) calls", s[S_BLOG7], 2);
    check("real blog(6 ints) calls", s[S_BLOG6], 1);
    check("real openView calls", s[S_OPEN], 1);
    check("real closeView calls", s[S_CLOSE], 1);
    check("real IdSoTable::add calls", s[S_IDSO], 4);
    printf("t_keys: argsum=%08lx queue=%08lx returns=%08lx\n", (unsigned long)s[S_ARGSUM],
           (unsigned long)s[S_QSUM], (unsigned long)s[S_RETSUM]);
    printf("t_keys: %d checks, %d failed\n", checks, failed);
    return failed;
}
