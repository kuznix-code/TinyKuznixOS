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
    # git.musl-libc.org often resets connections; GitHub's mirror first (git.musl-libc.org is unreachable from GitHub Actions), then the release tarball
    MIRRORS="https://github.com/bminor/musl.git https://git.musl-libc.org/git/musl"
    export GIT_TERMINAL_PROMPT=0   # never ask for a username
    VER=${MUSL_VERSION:-}
    if [ -z "$VER" ]; then
      for m in $MIRRORS; do
        VER=$(timeout 60 git ls-remote --tags --refs "$m" 'v1.*' 2>/dev/null | sed 's#.*refs/tags/##' | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' | sort -V | tail -1 || true)
        [ -n "$VER" ] && break
      done
      [ -n "$VER" ] || VER=v1.2.5
    fi
    echo "musl $VER" >&2
    got=0
    for i in 1 2; do
      for m in $MIRRORS; do
        rm -rf "$SRC/musl"
        if timeout 180 git clone -q --depth 1 --branch "$VER" "$m" "$SRC/musl"; then got=1; break 2; fi
        echo "musl: $m failed, trying the next mirror" >&2
      done
      sleep 5
    done
    if [ $got = 0 ]; then
      rm -rf "$SRC/musl"; mkdir -p "$SRC/musl"
      T="$SRC/musl.tar.gz"
      curl -fL --retry 3 -o "$T" "https://musl.libc.org/releases/musl-${VER#v}.tar.gz" &&
        tar -xf "$T" -C "$SRC/musl" --strip-components=1 || { echo "could not fetch musl (try MUSL_TARBALL=/path/musl-${VER#v}.tar.gz)" >&2; exit 1; }
    fi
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
