# nex5n-arm:1 -- ARM cross compiler + qemu user mode, for building code that
# runs under the NEX-5N's own loader (sonyld.so) and libc (libsonyc.so).
#   docker build -t nex5n-arm:1 research/toolchain
# Debian's gcc-arm-linux-gnueabi is soft-float EABI (armel), which matches the
# camera's userland. We never link the host (Debian armel) glibc into outputs:
# see build-tests.sh (-nostdlib + Sony's libs from the sysroot).
FROM debian:bookworm-slim
RUN apt-get update -qq \
 && apt-get install -y -qq --no-install-recommends \
      gcc-arm-linux-gnueabi g++-arm-linux-gnueabi binutils-arm-linux-gnueabi \
      qemu-user-static file python3 python3-pyelftools make \
      >/dev/null \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /work
