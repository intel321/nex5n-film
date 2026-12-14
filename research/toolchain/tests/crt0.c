/* crt0.c: program start-up for executables that run on Sony's libc.
 *
 * Debian's crt1.o calls glibc's __libc_start_main, which libsonyc does not
 * have. Sony's own start code (copied from busybox's entry point, firmware
 * 1.00) calls libsonyc's ___start instead:
 *
 *   ___start(argc, argv, envp, obj_main,          r0-r3
 *            cleanup, main, init, fini, 0)         stack
 *
 * obj_main and cleanup arrive from the loader in r1 and r2; ___start checks
 * obj_main's magic, sets environ and __progname, initialises malloc and
 * threads, atexit(fini), calls init(), then exit(main(argc, argv, envp)).
 * Like glibc's old csu code, init/fini must run the program's own
 * .init_array/.fini_array: the loader only does that for shared objects.
 */
typedef void (*fn)(void);
extern fn __init_array_start[] __attribute__((weak, visibility("hidden")));
extern fn __init_array_end[] __attribute__((weak, visibility("hidden")));
extern fn __fini_array_start[] __attribute__((weak, visibility("hidden")));
extern fn __fini_array_end[] __attribute__((weak, visibility("hidden")));

__attribute__((used)) static void csu_init(void)
{
    for (fn *p = __init_array_start; p < __init_array_end; p++)
        (*p)();
}

__attribute__((used)) static void csu_fini(void)
{
    for (fn *p = __fini_array_end; p > __fini_array_start;)
        (*--p)();
}

__asm__(
    "    .text\n"
    "    .arm\n"
    "    .global _start\n"
    "    .type _start, %function\n"
    "_start:\n"
    "    mov   r4, r2\n"               /* loader's cleanup function */
    "    mov   r3, r1\n"               /* loader's Obj_Entry for this program */
    "    ldr   r0, [sp]\n"             /* argc */
    "    add   r1, sp, #4\n"           /* argv */
    "    add   r2, r1, r0, lsl #2\n"
    "    add   r2, r2, #4\n"           /* envp = argv + argc + 1 */
    "    bic   sp, sp, #7\n"           /* 8-byte align (AAPCS) */
    "    sub   sp, sp, #24\n"
    "    str   r4, [sp]\n"
    "    ldr   r4, =main\n"
    "    str   r4, [sp, #4]\n"
    "    ldr   r4, =csu_init\n"
    "    str   r4, [sp, #8]\n"
    "    ldr   r4, =csu_fini\n"
    "    str   r4, [sp, #12]\n"
    "    mov   r4, #0\n"
    "    str   r4, [sp, #16]\n"
    "    b     ___start\n"             /* never returns */
    "    .ltorg\n"
    "    .size _start, . - _start\n");
