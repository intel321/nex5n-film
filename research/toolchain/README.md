# ARM toolchain for the NEX-5N (offline)

Builds code that loads under the camera's own loader (`sonyld.so`) and libc
(`libsonyc.so`), and proves it under qemu before anything touches the camera.
Everything runs in Docker; nothing here talks to the camera.

| File | What |
|---|---|
| `Dockerfile` | `nex5n-arm:1`: Debian bookworm, `gcc-arm-linux-gnueabi` 12.2 (soft-float EABI), qemu-user-static 7.2, pyelftools |
| `mksysroot.sh`, `mksysroot.py` | Build the sysroot in `research/tools/sysroot/` (git-ignored) from the firmware 1.00 NAND dump |
| `qrun.sh` | Run a camera program under qemu, chrooted into a copy of the sysroot (in the container) |
| `test.sh` | Build the tests and run every proof (`tests/build.sh`, `tests/run.sh`) |
| `tests/freestanding.c` | (a) preload library, no libc, raw `write` syscall |
| `tests/hook.c` | (b) preload library on libsonyc: interposes `fputs` and `write`, forwards with `dlsym(RTLD_NEXT)` |
| `tests/crt0.c`, `tests/hello.c` | (c) executable on libsonyc, with start-up code that calls Sony's `___start` |
| `tests/sonylibc.h` | Maps the glibc header macros that libsonyc lacks (`stdout`, `errno`, `assert`, `RTLD_DEFAULT`) |

## Use (Git Bash, repo root)

    docker build -t nex5n-arm:1 research/toolchain     # ~20 s
    sh research/toolchain/mksysroot.sh                 # ~15 s, writes research/tools/sysroot/
    sh research/toolchain/test.sh                      # ~5 s, writes research/tools/build/

Run anything by hand (the build outputs show up as `/tmp/t` in the chroot):

    export MSYS_NO_PATHCONV=1
    docker run --rm -v "$(pwd -W)/research/toolchain:/tc:ro" \
      -v "$(pwd -W)/research/tools/sysroot:/sysroot:ro" \
      -v "$(pwd -W)/research/tools/build:/out" nex5n-arm:1 \
      sh /tc/qrun.sh -E LD_PRELOAD=/tmp/t/libhook.so /bin/busybox echo hello world

`qrun.sh` options before the program are qemu's: `-E VAR=value`, `-strace`, `-cpu`.

## The sysroot

The Windows-side `*_unpacked` folders lost every symlink (fwtool's `writeFileTree` writes only
directories and regular files). `mksysroot.py` re-reads the images themselves with fwtool's
readers, in Linux: the root fs (axfs, `nflasha3_unpacked_unpacked/initrd.img`) to `/`, and `/usr`
(ext2, `nflasha8_unpacked`) to `/usr`. It writes real symlinks (Docker Desktop stores them fine on
the Windows bind mount) and skips device nodes. It found 78 links in the images, including all the
ones the loader needs, so **no fix-ups were needed** (`sysroot/SYSROOT-FIXES.txt` stays empty):

    /lib/libsonyld.so        -> sonyld.so                (PT_INTERP of every program)
    /lib/libsonystdc++.so.6  -> libsonystdc++.so.6.0.10  (DT_NEEDED of im.elf, libObj.so...)
    /lib/libsonystdc++.so    -> libsonystdc++.so.6.0.10
    /lib/libsonygcc_s.so     -> libsonygcc_s.so.1
    /usr/lib/libz.so.1 -> libz.so.1.2.3, libncurses.so.5 -> libncurses.so.5.7, ...
    /bin/* and /sbin/* applets -> busybox

All PT_INTERP and DT_NEEDED names of the 164 ELF files resolve.

**Why a chroot and not `qemu-arm -L sysroot`:** with `-L`, a path missing from the sysroot falls
back to the container's own file. The loader opens `/etc/ld.so.cache` (absent on the camera), gets
Debian's glibc cache, rejects it (`Magic dint match for the file: /etc/ld.so.cache`), and then finds
no `libsony*.so` at all. In the chroot it gets ENOENT, as on the camera, and searches `/lib` then
`/usr/lib`.

## What Sony's userland is (firmware 1.00)

- **`sonyld.so` is NetBSD's `ld.elf_so`** (2008 RCS ids: `rtld.c 1.123`, `reloc.c 1.95`…), and
  **libsonyc is a NetBSD-derived libc** on Linux syscalls (`slibc_*`, `__sF`, `__errno`, `___start`).
  Built with `GCC 4.3.3 (Sony CE Linux 6.0.0.4)`, `Tag_CPU_name ARM926EJ-S`, v5TEJ.
- The loader runs both `DT_INIT` and `DT_INIT_ARRAY` of shared objects (DT_INIT first), handles
  `DT_HASH` and `DT_GNU_HASH`, honours `LD_PRELOAD`, `LD_LIBRARY_PATH`, `LD_BIND_NOW`,
  `LD_TRACE_LOADED_OBJECTS` (an ldd). `LD_DEBUG` prints nothing (compiled out).
- No glibc symbol versioning in libsonyc/libsonydl/sonyld. Only libsonygcc_s, libproc and
  libsonystdc++ carry versions. Our outputs have none.
- Syscalls are EABI (`svc 0`, number in r7); `open`/`mmap` pass flags straight to the kernel, so
  Linux `O_*`/`PROT_*`/`MAP_*` values from Debian's headers are right.
- An executable's own `.init_array` is run by its start-up code, not the loader (busybox's crt does
  what glibc's old `__libc_csu_init` did); `tests/crt0.c` does the same.

## Compiler and linker flags (from `tests/build.sh`)

    CFLAGS = -marm -march=armv6k -mtune=mpcore -mfloat-abi=soft -Os -Wall
             -fno-stack-protector -U_FORTIFY_SOURCE -fno-unwind-tables -fno-asynchronous-unwind-tables
    common = -nostdlib -Wl,--hash-style=both -Wl,-z,noseparate-code
             -L$SYSROOT/lib -L$SYSROOT/usr/lib -Wl,-rpath-link=$SYSROOT/lib:$SYSROOT/usr/lib
    library:    -fPIC -shared -Wl,-z,defs  <common>  ...  -lsonydl -lsonyc -lgcc
    executable: -fno-pie -no-pie -nostartfiles -Wl,--dynamic-linker=/lib/libsonyld.so <common>
                crt0.c ... -lsonyc -lgcc

- `-nostdlib` + Sony's libs: no Debian glibc, crt files or libc_nonshared. Static `-lgcc` only for
  compiler helpers (division etc.).
- `-Wl,-z,defs` turns any symbol libsonyc lacks into a link error. That is what catches the glibc
  header traps: `stdout`/`stderr` (libsonyc has `__sF`, FILE is 88 bytes), `errno`
  (`__errno_location` vs `__errno`), `assert` (`__assert_fail` vs `__assert`), `__stack_chk_fail`.
  Include `tests/sonylibc.h` after the system headers.
- `-z noseparate-code`: NetBSD's loader insists on exactly two PT_LOADs.
- `-Os` also keeps glibc's extern-inline stdio helpers (which poke into glibc's FILE) out.
- Don't use from glibc headers without checking: `struct stat` (libsonyc's `stat` converts from
  `stat64` into its own layout), `struct utsname`, `RTLD_LOCAL`/`RTLD_NOLOAD` (different values),
  `strerror` texts (NetBSD's table), anything with `FILE` internals.

## Proven under qemu (`test.sh` output, `-cpu arm11mpcore`)

    1. hello from sony busybox            (stock busybox, Sony loader + libc; uname -srm: Linux 2.6.29 armv6l; ls; ash)
    a. [freestanding] DT_INIT function ran
       [freestanding] .init_array constructor ran
    b. [hook] constructor: pid 59
       [hook] dlsym(RTLD_NEXT)=0x3ff1fe78  dlopen(libsonyc.so)+dlsym=0x3ff1fe78  RTLD_DEFAULT(-2)=0x3ffc0668 (ours 0x3ffc0668)  handle 0=0x3ffc0668 (no error)
       [hook] open(missing)=-1 errno=2 (No such file or directory)
       [hook] first fputs: early malloc intact, new block separate
       <hello> <world>                    (busybox echo hello world, through our fputs)
       [hook] destructor: write() intercepted 3 times
    c. [hello] pid 75, argc 3, constructor ran ... getenv(HELLO) = from-env ... rc=7
    c2. the same program as Thumb-1 code: its fputs call goes through the PLT's Thumb stub into our ARM hook
    d. im.elf with libfree.so preloaded: im.elf's 26 libraries load, both our constructors run,
       then it stops at "open /dev/uipc error" and segfaults (no devices in the container)

- `RTLD_NEXT` works; it equals `dlopen("libsonyc.so") + dlsym`. Sony's `dlsym` passes its caller's
  return address to the loader, so `RTLD_NEXT` is relative to the calling library.
- The 3 intercepted `write()` calls all came from inside libsonyc (stdio flushing): **a library's
  calls to its own exported functions go through its PLT and are interposable.** That is the
  `libObj.so` → `GRM_*` case (no `DT_SYMBOLIC`).
- `malloc` in a preload constructor (before the program's `___start` runs `initialize_malloc`)
  works: malloc initialises itself lazily on first use (our own `printf`), and the block was intact
  and separate from later ones after `___start`.
- Init order: a preload's constructors run right after its own dependencies (libsonyc...). With
  im.elf, `-strace` shows libfree's two lines before any syscall made by im.elf's libraries or its
  start-up code.
- qemu's default CPU accepts ARMv7 code; with `-cpu arm11mpcore` (qrun's default) a `movw` dies with
  SIGILL. Sony's busybox, im.elf's start-up and all our outputs run under it.

## Failed or limited, and why

- **A missing or relative `LD_PRELOAD` entry is fatal**: `Cannot open "libfree.so"`, exit 1, the
  program never starts, even with `LD_LIBRARY_PATH`. On the camera, a wrong path would stop
  `im.elf` from starting at all. Use absolute paths; `:` or space separate several.
- **`LD_BIND_NOW=1` kills im.elf**: `/usr/lib/libObj.so: Undefined PLT symbol "core_sync_set_event"`.
  Nothing in the dump defines it; lazy binding hides it on the camera. Never set it for im.elf.
- `LD_DEBUG` is compiled out of `sonyld.so`; use `LD_TRACE_LOADED_OBJECTS=1` or qemu `-strace`.
- im.elf can't run past its first device open under qemu, so the GRM hooks themselves can only be
  tested on the camera (or against a stub that fakes `/dev/uipc`, not attempted).
- A GCC trap hit while probing: local register variables (`register long r0 asm("r0")`) are
  clobbered if a function call (e.g. `strlen`) happens between setting them and the `asm`. Compute
  arguments first (see `freestanding.c`).

## For the real im.elf hook library

- **C, ARM state (`-marm`), `-march=armv6k`, soft float, the flags above.** libObj.so is Thumb-1;
  interworking through the PLT works (proven by c2). ARM mode keeps hand-written trampolines simple.
- **Link only `-lsonydl -lsonyc` (+ static `-lgcc`)**; add `-lsonypthread` only if you create
  threads. Avoid C++: libsonystdc++ is GCC 4.3's libstdc++ (6.0.10), older than Debian's headers
  (dual ABI, newer symbols). To hook C++ methods, define the mangled name as an `extern "C"`-style
  C function taking `this` first, and forward through `dlsym(RTLD_NEXT, "_ZN...")`.
- Interpose exported functions by defining the same name and forwarding through
  `dlsym(RTLD_NEXT, ...)`; resolve the real pointer lazily on first call as well as in the
  constructor, so the hook works whatever the init order.
- Keep the constructor tiny: no threads, no blocking. im.elf runs ~120 threads: hooks must be
  thread-safe and re-entrant, and must not call back into what they hook (see `hook.c`'s pattern).
- Memory is tight (0.7 MB free): the test libraries are 5-6 KB; keep it that way, no big buffers.
- Before the camera: run the final library here with `qrun.sh` against busybox (load/constructor)
  and with `LD_TRACE_LOADED_OBJECTS=1 /usr/bin/im.elf` (all names resolve), and check
  `readelf -d` shows only libsony* NEEDED entries and `nm -D --undefined-only` only libsonyc names.
