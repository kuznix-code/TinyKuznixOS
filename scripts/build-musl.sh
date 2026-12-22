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
    # The release tarball first (git.musl-libc.org resets connections and is unreachable from GitHub Actions; the GitHub "mirror"
    # asks for credentials, so it is not used). Version: MUSL_VERSION, else the newest tag git.musl-libc.org reports within 15 s, else v1.2.5.
    export GIT_TERMINAL_PROMPT=0
    VER=${MUSL_VERSION:-}
    [ -n "$VER" ] || VER=$(timeout 15 git ls-remote --tags --refs https://git.musl-libc.org/git/musl 'v1.*' 2>/dev/null | sed 's#.*refs/tags/##' | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' | sort -V | tail -1 || true)
    [ -n "$VER" ] || VER=v1.2.5
    echo "musl $VER" >&2
    got=0
    T="$SRC/musl.tar.gz"
    V=${VER#v}
    for url in "https://musl.libc.org/releases/musl-$V.tar.gz" \
               "https://toolchains.bootlin.com/downloads/releases/sources/musl-$V/musl-$V.tar.gz" \
               "https://musl.libc.org/releases/musl-$V.tar.gz"; do     # (the first mirror gets a second try)
      if curl -fL --connect-timeout 20 --max-time 120 -o "$T" "$url" &&
         mkdir -p "$SRC/musl" && tar -xf "$T" -C "$SRC/musl" --strip-components=1; then got=1; break; fi
      echo "musl: $url failed" >&2; rm -rf "$SRC/musl"; sleep 2
    done
    if [ $got = 0 ]; then
      echo "musl: tarball failed, trying git" >&2
      timeout 120 git clone -q --depth 1 --branch "$VER" https://git.musl-libc.org/git/musl "$SRC/musl" ||
        { echo "could not fetch musl (try MUSL_TARBALL=/path/musl-${VER#v}.tar.gz)" >&2; exit 1; }
    fi
  fi
 (cd "$SRC/musl" &&
   CC=gcc CFLAGS="-O2 -march=x86-64 -mtune=generic" ./configure --prefix="$PREFIX" --disable-shared >/dev/null &&
   make -j"$(nproc)" >/dev/null && make install >/dev/null)
  rm -rf "$SRC"
fi
# kernel headers for programs that include <linux/...> (same trick as Debian's musl-tools). Runs on every call, so a prefix with a
# dangling link is repaired. asm/ is in a multiarch directory on Debian/Ubuntu and in /usr/include/asm on Arch, Fedora, Alpine...
HDR=${HOST_INCLUDE:-/usr/include}
ASM=$HDR/asm
[ -f "$ASM/types.h" ] || ASM=$HDR/$(gcc -print-multiarch 2>/dev/null)/asm
[ -f "$ASM/types.h" ] || ASM=$HDR/x86_64-linux-gnu/asm
[ -f "$ASM/types.h" ] || { echo "build-musl: kernel headers not found (asm/types.h); install linux-api-headers / linux-libc-dev / kernel-headers" >&2; exit 1; }
for d in linux asm-generic mtd; do [ ! -d "$HDR/$d" ] || ln -sfn "$HDR/$d" "$PREFIX/include/$d"; done
ln -sfn "$ASM" "$PREFIX/include/asm"
echo "$PREFIX/bin/musl-gcc"
