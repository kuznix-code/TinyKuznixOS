#!/bin/sh
# build-musl.sh [prefix] - build the latest musl for the baseline x86-64 CPU (no AVX/BMI) and print the path of its compiler wrapper (bin/musl-gcc).
#   The compiler is chosen by scripts/toolchain.sh: DEPS_CC=gcc|clang (or make menuconfig -> Toolchain), target [arch]-pc-linux-gnu:
#   gcc -> [target]-gcc, clang -> clang --target=[target].  bin/musl-gcc is always the wrapper to use (for clang it is a musl-clang script).
# Distro musl-tools packages can be built for x86-64-v3, which crashes with #UD on QEMU's default CPU and older PCs.
#   MUSL_VERSION=v1.2.5   pin a release tag (default: the newest v1.* release tag of git.musl-libc.org)
#   MUSL_TARBALL=FILE     build from a local musl-X.Y.Z.tar.gz instead of cloning
set -e
PREFIX=${1:-$PWD/build/musl}
. "$(dirname "$0")/toolchain.sh"
tc_select
STAMP="$TC_KIND $TC_TARGET"
if [ -x "$PREFIX/bin/musl-gcc" ] && [ "$(cat "$PREFIX/.toolchain" 2>/dev/null)" != "$STAMP" ] && [ -f "$PREFIX/.toolchain" ]; then
  echo "musl: toolchain changed ($(cat "$PREFIX/.toolchain") -> $STAMP), rebuilding" >&2
  rm -rf "$PREFIX"
fi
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
   CC="$TC_CC" CFLAGS="$TC_CFLAGS" ./configure --prefix="$PREFIX" --target="$TC_TARGET" --disable-shared >/dev/null &&
   make -j"$(nproc)" >/dev/null && make install >/dev/null)
  if [ "$TC_KIND" = clang ]; then
    tc_clang_wrapper "$PREFIX"
    cp "$PREFIX/bin/musl-clang" "$PREFIX/bin/musl-gcc"   # the rest of the build (and the Makefile) calls bin/musl-gcc
  else
    tc_gcc_wrapper "$PREFIX"
  fi
  printf '%s\n' "$STAMP" > "$PREFIX/.toolchain"
  # kernel headers for programs that include <linux/...> (same trick as Debian's musl-tools)
  for d in linux asm-generic mtd; do [ -e "$PREFIX/include/$d" ] || ln -s /usr/include/$d "$PREFIX/include/$d"; done
  [ -e "$PREFIX/include/asm" ] || ln -s /usr/include/x86_64-linux-gnu/asm "$PREFIX/include/asm"
  rm -rf "$SRC"
fi
echo "$PREFIX/bin/musl-gcc"
