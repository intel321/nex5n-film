/* Test a: a preload library with no libc at all.
 * Two constructors, to find out which mechanism Sony's loader (NetBSD
 * ld.elf_so derived) runs for a preloaded object:
 *   - ctor_array: __attribute__((constructor)), lands in .init_array (DT_INIT_ARRAY)
 *   - ctor_dtinit: named as DT_INIT by the link flag -Wl,-init=ctor_dtinit
 * Each prints one line with a raw EABI write syscall (r7 = 4, svc 0), the
 * same sequence libsonyc's own write() uses. */
#define SYS_write 4

static long sys_write(int fd, const char *buf, unsigned long len)
{
    register long r0 __asm__("r0") = fd;
    register long r1 __asm__("r1") = (long)buf;
    register long r2 __asm__("r2") = (long)len;
    register long r7 __asm__("r7") = SYS_write;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}

#define SAY(s) sys_write(2, s, sizeof(s) - 1)

__attribute__((constructor)) static void ctor_array(void)
{
    SAY("[freestanding] .init_array constructor ran\n");
}

/* exported (default visibility) so the linker's -init= can find it */
void ctor_dtinit(void)
{
    SAY("[freestanding] DT_INIT function ran\n");
}
