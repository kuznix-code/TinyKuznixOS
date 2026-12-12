#!/bin/sh
# build-musl.sh [prefix] - build musl for the baseline x86-64 CPU (no AVX/BMI) and print the path of its musl-gcc.
# Distro musl-tools packages can be built for x86-64-v3, which crashes with #UD on QEMU's default CPU and older PCs.
set -e
PREFIX=${1:-$PWD/build/musl}
VER=${MUSL_VERSION:-v1.2.5}
if [ ! -x "$PREFIX/bin/musl-gcc" ]; then
  SRC=$(mktemp -d)
  for i in 1 2 3 4; do
    rm -rf "$SRC/musl"
    git clone -q --depth 1 --branch "$VER" https://git.musl-libc.org/git/musl "$SRC/musl" && break
    [ $i = 4 ] && { echo "could not fetch musl" >&2; exit 1; }
    sleep 10
  done
  (cd "$SRC/musl" &&
   CC=gcc CFLAGS="-O2 -march=x86-64 -mtune=generic" ./configure --prefix="$PREFIX" --disable-shared >/dev/null &&
   make -j"$(nproc)" >/dev/null && make install >/dev/null)
  # kernel headers for programs that include <linux/...> (same trick as Debian's musl-tools)
  for d in linux asm-generic; do [ -e "$PREFIX/include/$d" ] || ln -s /usr/include/$d "$PREFIX/include/$d"; done
  [ -e "$PREFIX/include/asm" ] || ln -s /usr/include/x86_64-linux-gnu/asm "$PREFIX/include/asm"
  rm -rf "$SRC"
fi
echo "$PREFIX/bin/musl-gcc"
