#!/bin/sh
# build-musl.sh [prefix] - build the latest musl for the baseline x86-64 CPU (no AVX/BMI) and print the path of its musl-gcc.
# Distro musl-tools packages can be built for x86-64-v3, which crashes with #UD on QEMU's default CPU and older PCs.
#   MUSL_VERSION=v1.2.5   pin a release tag (default: the newest v1.* release tag of git.musl-libc.org)
#   MUSL_TARBALL=FILE     build from a local musl-X.Y.Z.tar.gz instead of cloning
set -e
PREFIX=${1:-$PWD/build/musl}
if [ ! -x "$PREFIX/bin/musl-gcc" ]; then
  SRC=$(mktemp -d)
  if [ -n "${MUSL_TARBALL:-}" ]; then
    mkdir -p "$SRC/musl" && tar -xf "$MUSL_TARBALL" -C "$SRC/musl" --strip-components=1
  else
    VER=${MUSL_VERSION:-}
    if [ -z "$VER" ]; then
      VER=$(git ls-remote --tags --refs https://git.musl-libc.org/git/musl 'v1.*' 2>/dev/null | sed 's#.*refs/tags/##' | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' | sort -V | tail -1 || true)
      [ -n "$VER" ] || VER=v1.2.5
    fi
    echo "musl $VER" >&2
    for i in 1 2 3 4; do
      rm -rf "$SRC/musl"
      git clone -q --depth 1 --branch "$VER" https://git.musl-libc.org/git/musl "$SRC/musl" && break
      [ $i = 4 ] && { echo "could not fetch musl" >&2; exit 1; }
      sleep 10
    done
  fi
  (cd "$SRC/musl" &&
   CC=gcc CFLAGS="-O2 -march=x86-64 -mtune=generic" ./configure --prefix="$PREFIX" --disable-shared >/dev/null &&
   make -j"$(nproc)" >/dev/null && make install >/dev/null)
  # kernel headers for programs that include <linux/...> (same trick as Debian's musl-tools)
  for d in linux asm-generic mtd; do [ -e "$PREFIX/include/$d" ] || ln -s /usr/include/$d "$PREFIX/include/$d"; done
  [ -e "$PREFIX/include/asm" ] || ln -s /usr/include/x86_64-linux-gnu/asm "$PREFIX/include/asm"
  rm -rf "$SRC"
fi
echo "$PREFIX/bin/musl-gcc"
