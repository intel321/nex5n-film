/* sonylibc.h: include AFTER the system headers when building against Sony's
 * libsonyc.so with Debian's (glibc) headers.
 *
 * libsonyc is NetBSD-libc derived (sonyld.so is NetBSD ld.elf_so). Plain
 * function calls (printf, write, open, mmap, dlsym...) are ABI compatible, but
 * a few glibc header macros name symbols libsonyc does not have. With
 * -Wl,-z,defs (shared libs) the link fails loudly on those; this header maps
 * them to what libsonyc really exports. Values checked against the firmware
 * 1.00 dump (see research/toolchain/README.md).
 */
#ifndef SONYLIBC_H
#define SONYLIBC_H

/* stdio: no stdin/stdout/stderr symbols, NetBSD's __sF[3] array instead.
 * sizeof(FILE) is 88 (0x58): __sF is 264 bytes, and busybox addresses
 * stdout as __sF+0x58 and stderr as __sF+0xb0. */
#ifdef stdout
extern char __sF[3 * 88];
#undef stdin
#undef stdout
#undef stderr
#define stdin  ((FILE *)(void *)(__sF + 0))
#define stdout ((FILE *)(void *)(__sF + 88))
#define stderr ((FILE *)(void *)(__sF + 176))
#endif

/* errno: NetBSD's __errno(), not glibc's __errno_location(). */
#ifdef errno
extern int *__errno(void);
#undef errno
#define errno (*__errno())
#endif

/* dlfcn: RTLD_NEXT is (void *)-1 in both and works. RTLD_DEFAULT is 0 in
 * glibc and (void *)-2 in NetBSD; tests/hook.c shows sonyld.so treats both
 * the same, so this just uses the native value. RTLD_LOCAL is 0x200 in
 * NetBSD (glibc 0), RTLD_NOLOAD 0x8 (glibc 4): don't use those two. */
#ifdef RTLD_DEFAULT
#undef RTLD_DEFAULT
#define RTLD_DEFAULT ((void *)-2)
#define RTLD_SELF    ((void *)-3)
#endif

/* assert(): glibc's expands to __assert_fail, libsonyc has NetBSD's
 * __assert(file, line, expr) only. */
#ifdef assert
extern void __assert(const char *, int, const char *) __attribute__((noreturn));
#undef assert
#ifdef NDEBUG
#define assert(e) ((void)0)
#else
#define assert(e) ((e) ? (void)0 : __assert(__FILE__, __LINE__, #e))
#endif
#endif

#endif
