/* Test c: a small executable on Sony's libc (start-up code in crt0.c).
 * Prints its pid and arguments, reads an environment variable, checks errno
 * and stderr, and that its own constructor/destructor ran. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "sonylibc.h"

static int ctor_ran;

__attribute__((constructor)) static void hello_ctor(void) { ctor_ran = 1; }
__attribute__((destructor)) static void hello_dtor(void)
{
    static const char msg[] = "[hello] destructor ran\n";
    write(1, msg, sizeof msg - 1);
}

int main(int argc, char **argv)
{
    printf("[hello] pid %d, argc %d, constructor %s\n", (int)getpid(), argc,
           ctor_ran ? "ran" : "DID NOT RUN");
    for (int i = 0; i < argc; i++)
        printf("[hello] argv[%d] = %s\n", i, argv[i]);
    const char *v = getenv("HELLO");
    printf("[hello] getenv(HELLO) = %s\n", v ? v : "(unset)");
    errno = 0;
    if (chdir("/no/such/dir") < 0)
        printf("[hello] chdir(missing): errno %d (%s)\n", errno, strerror(errno));
    fprintf(stderr, "[hello] this line went to stderr\n");
    return 7;   /* exit status passes through ___start's exit() */
}
