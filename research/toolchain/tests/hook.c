/* Test b: a libsonyc-linked preload library that interposes a libc function.
 *
 * busybox's echo prints each argument with fputs() (found with a probe that
 * hooked fputs/puts/putchar/fputc/fwrite/fflush/write), so we interpose
 * fputs and wrap every string in <...>, forwarding to the real fputs.
 *
 * The constructor uses printf/getpid, checks errno, and compares the ways of
 * finding the real fputs: dlsym(RTLD_NEXT), dlopen("libsonyc.so") + dlsym,
 * RTLD_DEFAULT (NetBSD's -2) and glibc's RTLD_DEFAULT (0).
 * It also mallocs before the program's ___start() has run initialize_malloc(),
 * and checks on the first hooked call that the block survived.
 *
 * It also interposes write() and counts the calls: busybox's fflush ends in
 * libsonyc's own stdio code, which calls write() through libsonyc's PLT. So
 * a library's calls to its own exported functions are interposable too (the
 * case of libObj.so calling its exported GRM_* functions). */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "sonylibc.h"

static int (*real_fputs)(const char *, FILE *);
static ssize_t (*real_write)(int, const void *, size_t);
static int write_calls;
static char *early;            /* malloc'd in the constructor */
static int first_call = 1;

__attribute__((constructor)) static void hook_init(void)
{
    printf("[hook] constructor: pid %d\n", (int)getpid());

    void *next = dlsym(RTLD_NEXT, "fputs");
    void *h = dlopen("libsonyc.so", RTLD_LAZY);
    void *viaopen = h ? dlsym(h, "fputs") : NULL;
    void *dflt = dlsym(RTLD_DEFAULT, "fputs");          /* (void *)-2 */
    void *glibc_dflt = dlsym((void *)0, "fputs");       /* glibc's value */
    const char *err = dlerror();
    printf("[hook] dlsym(RTLD_NEXT)=%p  dlopen(libsonyc.so)+dlsym=%p  "
           "RTLD_DEFAULT(-2)=%p (ours %p)  handle 0=%p (%s)\n",
           next, viaopen, dflt, (void *)&fputs, glibc_dflt, err ? err : "no error");
    real_fputs = next ? next : viaopen;   /* fallback if RTLD_NEXT fails */

    errno = 0;
    int fd = open("/no/such/file", O_RDONLY);
    printf("[hook] open(missing)=%d errno=%d (%s)\n", fd, errno, strerror(errno));

    early = malloc(64);
    if (early)
        memset(early, 'A', 64);
    fflush(stdout);    /* stdout here is __sF+88, see sonylibc.h */
}

/* The interposed function. busybox -> PLT -> here (we are searched first). */
int fputs(const char *s, FILE *f)
{
    if (!real_fputs)   /* in case something calls us before the constructor */
        real_fputs = dlsym(RTLD_NEXT, "fputs");
    if (first_call) {
        first_call = 0;
        char *later = malloc(64);
        int intact = early && early[0] == 'A' && early[63] == 'A';
        int apart = later && (later >= early + 64 || later + 64 <= early);
        fprintf(stderr, "[hook] first fputs: early malloc %s, new block %s\n",
                intact ? "intact" : "CORRUPTED", apart ? "separate" : "OVERLAPS");
    }
    real_fputs("<", f);
    real_fputs(s, f);
    return real_fputs(">", f);
}

/* Second interposer: counts every write(), including libsonyc-internal ones. */
ssize_t write(int fd, const void *buf, size_t n)
{
    if (!real_write)
        real_write = dlsym(RTLD_NEXT, "write");
    write_calls++;
    return real_write(fd, buf, n);
}

__attribute__((destructor)) static void hook_fini(void)
{
    char line[96];
    int n = snprintf(line, sizeof line, "[hook] destructor: write() intercepted %d times\n",
                     write_calls);
    write(2, line, n);
}
