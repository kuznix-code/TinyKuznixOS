#!/bin/sh
# build-deps.sh [component ...] - build TinyKuznixOS' userland dependencies, all static and linked against musl:
#
#     musl  ->  busybox  ->  (zlib, openssl)  ->  apk-tools  ->  (ncurses)  ->  nano  ->  fastfetch
#
# Everything lands in build/deps/<arch>/ :
#     musl/            the musl toolchain (musl-gcc)                 prefix/   static libraries used while building
#     rootfs/          files to merge into the image: /bin/busybox + applet links, /sbin/apk, /usr/bin/nano, /usr/bin/fastfetch,
#                      /etc/apk/{repositories,keys}
# `make build-deps` runs this; `make` / `make all` runs it first.  Re-running skips every component that is already built
# (delete build/deps to rebuild).  With no argument all components are built.
#
# Sources (override any of them with the environment variables in brackets):
#     musl        latest release of git.musl-libc.org             [MUSL_VERSION]
#     busybox     1.38.0   https://busybox.net/downloads/busybox-1.38.0.tar.bz2   [BUSYBOX_VERSION, BUSYBOX_URL]
#     apk-tools   v3.0.8   https://github.com/alpinelinux/apk-tools (git tag)      [APK_VERSION, APK_URL]
#     nano        latest   https://www.nano-editor.org/dist/latest/               [NANO_VERSION, NANO_URL]
#     fastfetch   latest   https://github.com/fastfetch-cli/fastfetch (release)   [FASTFETCH_VERSION, FASTFETCH_URL]
#     zlib/openssl/ncurses are build dependencies of apk-tools / nano             [ZLIB_*, OPENSSL_*, NCURSES_*]
# Host tools: gcc make curl tar xz bzip2 perl meson ninja pkg-config cmake (apt: build-essential curl xz-utils bzip2 perl meson ninja-build pkg-config cmake)
# A *_URL may also be a local file path (used to build offline from pre-downloaded tarballs).
# Build logs are followed live; LIVE=0 shows only the tail at the end (LOG_TAIL=N lines, default 25, or all).
# STRICT=1 makes a failing nano/fastfetch fatal (otherwise they are skipped with a warning and the image is built without them).
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
ARCH=${ARCH:-amd64}
[ "$ARCH" = amd64 ] || { echo "build-deps: only ARCH=amd64 userland is supported (arm64/i686 are kernel boot paths only, see docs/PORTING.md)" >&2; exit 1; }
DEPSDIR=${DEPSDIR:-$ROOT/build/deps/$ARCH}
DL=${DL:-$ROOT/build/dl}
WORK=$DEPSDIR/work
PREFIX=$DEPSDIR/prefix
OUT=$DEPSDIR/rootfs
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 2)}
mkdir -p "$DL" "$WORK" "$PREFIX" "$OUT" "$DEPSDIR/stamps"

BUSYBOX_VERSION=${BUSYBOX_VERSION:-1.38.0}
APK_VERSION=${APK_VERSION:-v3.0.8}
ZLIB_VERSION=${ZLIB_VERSION:-1.3.1}
OPENSSL_VERSION=${OPENSSL_VERSION:-3.0.16}
NCURSES_VERSION=${NCURSES_VERSION:-6.5}
ALPINE_VERSION=${ALPINE_VERSION:-3.25}

say() { printf '\n==> %s\n' "$*"; }
# livelog NAME...: follow the build logs on screen while a package builds (LIVE=0 turns it off: only the tail is shown at the end)
LIVEPID=
livelog() {
  [ "${LIVE:-1}" = 1 ] || return 0
  fl=
  for n in "$@"; do : >"$WORK/$n.log"; fl="$fl $WORK/$n.log"; done
  tail -q -F -n +1 $fl 2>/dev/null &
  LIVEPID=$!
}
# (kill makes `wait` return 143, which would abort the whole script under set -e, hence the `|| true`)
livestop() {
  [ -z "$LIVEPID" ] && return 0
  sleep 1
  kill "$LIVEPID" 2>/dev/null || true
  wait "$LIVEPID" 2>/dev/null || true
  LIVEPID=
  return 0
}
trap 'livestop' EXIT
# showlog NAME...: stop the live view; with LIVE=0 print the tail of each log instead (LOG_TAIL=N lines, default 25, or all)
showlog() {
  livestop
  [ "${LIVE:-1}" = 1 ] && return 0
  for n in "$@"; do
    f=$WORK/$n.log; [ -f "$f" ] || continue
    echo "---- $n: $f ($(wc -l <"$f") lines) ----"
    if [ "${LOG_TAIL:-25}" = all ]; then cat "$f"; else tail -n "${LOG_TAIL:-25}" "$f"; fi
    echo "---- end $n ----"
  done
}
warn() { printf 'build-deps: warning: %s\n' "$*" >&2; }
done_() { [ -f "$DEPSDIR/stamps/$1" ]; }
mark() { : > "$DEPSDIR/stamps/$1"; }

# fetch URL|PATH -> prints the local file name (cached in $DL)
# *_TARBALL is an alias of *_URL (a local file)
for n in BUSYBOX ZLIB OPENSSL APK NCURSES NANO FASTFETCH; do
  eval "[ -n \"\${${n}_URL:-}\" ] || { [ -z \"\${${n}_TARBALL:-}\" ] || ${n}_URL=\$${n}_TARBALL; }"
done
fetch() {
  # an existing file (relative paths too) is used as is, nothing is downloaded
  if [ -f "$1" ]; then echo "$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"; return 0; fi
  case $1 in
    /*|./*) [ -f "$1" ] || { echo "build-deps: $1 not found" >&2; return 1; }; echo "$1"; return 0 ;;
    file://*) echo "${1#file://}"; return 0 ;;
  esac
  f=$DL/${2:-$(basename "$1")}              # $2: cache name (many projects ship "v1.0.tar.gz")
  if [ ! -s "$f" ]; then
    curl -fL --retry 4 --retry-delay 5 -sS -o "$f.part" "$1" || {
      echo "build-deps: cannot download $1" >&2; rm -f "$f.part"
      echo "  TLS errors like 'self-signed certificate in certificate chain' come from a proxy/antivirus/VPN on your network that" >&2
      echo "  re-signs HTTPS: install its CA (sudo cp ca.crt /usr/local/share/ca-certificates/ && sudo update-ca-certificates)," >&2
      echo "  or download the file in a browser and put it at: $f   (or pass its path via the matching *_URL=/path variable)" >&2
      return 1; }
    mv "$f.part" "$f"
  fi
  echo "$f"
}
# unpack TARBALL NAME -> prints the source directory (fresh each time)
unpack() {
  d=$WORK/$2; rm -rf "$d"; mkdir -p "$d"
  tar -xf "$1" -C "$d" --strip-components=1
  echo "$d"
}

# ---------------------------------------------------------------- musl
MUSLCC=${MUSL_CC:-}
build_musl() {
  [ -n "$MUSLCC" ] || MUSLCC=$("$ROOT/scripts/build-musl.sh" "$DEPSDIR/musl")
}

export_flags() {
  build_musl
  CC=$MUSLCC
  export CC
  export CFLAGS="-Os -march=x86-64 -mtune=generic -ffunction-sections -fdata-sections -I$PREFIX/include"
  export CPPFLAGS="-I$PREFIX/include"
  export LDFLAGS="-static -L$PREFIX/lib -Wl,--gc-sections"
  export PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig"
  export PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig"
}

# ---------------------------------------------------------------- busybox (defconfig, static)
build_busybox() {
  done_ busybox && return
  say "busybox $BUSYBOX_VERSION (defconfig, static)"
  livelog busybox
  export_flags
  tb=$(fetch "${BUSYBOX_URL:-https://busybox.net/downloads/busybox-$BUSYBOX_VERSION.tar.bz2}")
  src=$(unpack "$tb" busybox)
  (
    cd "$src"
    make defconfig >/dev/null
    sed -i 's/# CONFIG_STATIC is not set/CONFIG_STATIC=y/' .config
    # no `tc` applet (traffic control): useless here, and it breaks on newer kernel headers (CBQ structs were removed)
    sed -i 's/^CONFIG_TC=y/# CONFIG_TC is not set/' .config
    sed -i 's/^CONFIG_EXTRA_CFLAGS=.*/CONFIG_EXTRA_CFLAGS="-march=x86-64 -mtune=generic"/' .config
    yes "" | make oldconfig >/dev/null
    grep -q '^CONFIG_STATIC=y' .config || { echo "build-deps: CONFIG_STATIC is not enabled" >&2; exit 1; }
    make -j"$JOBS" CC="$CC" >"$WORK/busybox.log" 2>&1 || { tail -30 "$WORK/busybox.log" >&2; exit 1; }
    grep -q '^CONFIG_TC=y' .config && { echo "build-deps: CONFIG_TC is still enabled" >&2; exit 1; }
    make CC="$CC" CONFIG_PREFIX="$OUT" install >/dev/null
  )
  file "$OUT/bin/busybox" 2>/dev/null | grep -q 'statically linked' || warn "busybox does not look statically linked"
  showlog busybox
  mark busybox
}

# ---------------------------------------------------------------- zlib
build_zlib() {
  done_ zlib && return
  say "zlib $ZLIB_VERSION"
  livelog zlib
  export_flags
  tb=$(fetch "${ZLIB_URL:-https://github.com/madler/zlib/releases/download/v$ZLIB_VERSION/zlib-$ZLIB_VERSION.tar.gz}")
  src=$(unpack "$tb" zlib)
  (cd "$src" && CC="$CC" ./configure --static --prefix="$PREFIX" && make -j"$JOBS" && make install ) >"$WORK/zlib.log" 2>&1 || { echo "build-deps: zlib failed, last lines of $WORK/zlib.log:" >&2; tail -40 "$WORK/zlib.log" >&2; exit 1; }
  showlog zlib
  mark zlib
}

# ---------------------------------------------------------------- openssl (libcrypto/libssl for apk-tools)
build_openssl() {
  done_ openssl && return
  say "openssl $OPENSSL_VERSION (static, no asm)"
  livelog openssl
  export_flags
  tb=$(fetch "${OPENSSL_URL:-https://github.com/openssl/openssl/releases/download/openssl-$OPENSSL_VERSION/openssl-$OPENSSL_VERSION.tar.gz}")
  src=$(unpack "$tb" openssl)
  (cd "$src" && CC="$CC" ./Configure linux-x86_64 no-shared no-asm no-tests no-dso no-engine no-afalgeng no-async \
      --prefix="$PREFIX" --libdir=lib -static -Os && make -j"$JOBS" build_libs && make install_dev ) >"$WORK/openssl.log" 2>&1 || { echo "build-deps: openssl failed, last lines of $WORK/openssl.log:" >&2; tail -40 "$WORK/openssl.log" >&2; exit 1; }
  showlog openssl
  mark openssl
}

# ---------------------------------------------------------------- apk-tools (static apk)
build_apk() {
  done_ apk && return
  build_zlib; build_openssl
  say "apk-tools $APK_VERSION (static)"
  livelog apk-setup apk
  export_flags
  tb=$(fetch "${APK_URL:-https://github.com/alpinelinux/apk-tools/archive/refs/tags/$APK_VERSION.tar.gz}")
  src=$(unpack "$tb" apk-tools)
  (
    cd "$src"
    # apk-tools' meson build finds zlib/openssl through pkg-config; -static links them (and musl) in
    meson setup build --prefix=/usr --buildtype=minsize --default-library=static \
      -Dlua=disabled -Dpython=disabled -Dhelp=disabled -Ddocs=disabled -Dzstd=disabled \
      -Dc_args="-Os -march=x86-64 -mtune=generic -I$PREFIX/include" -Dc_link_args="-static -L$PREFIX/lib" >"$WORK/apk-setup.log" 2>&1 \
      || { tail -30 "$WORK/apk-setup.log" >&2; exit 1; }
    ninja -C build >"$WORK/apk.log" 2>&1 || { tail -30 "$WORK/apk.log" >&2; exit 1; }
    f=build/src/apk.static; [ -x "$f" ] || f=build/src/apk
    mkdir -p "$OUT/sbin"
    install -m 755 -s "$f" "$OUT/sbin/apk"
    file "$OUT/sbin/apk" 2>/dev/null | grep -q 'statically linked' || echo "build-deps: warning: apk is not statically linked (check $WORK/apk.log)" >&2
  )
  showlog apk-setup apk
  mark apk
}

# apk needs the signing keys (from Alpine's alpine-keys package) and an empty package database.
build_apk_config() {
  done_ apkcfg && return
  say "apk configuration (keys, database)"
  mkdir -p "$OUT/etc/apk/keys" "$OUT/lib/apk/db" "$OUT/var/cache/apk" "$OUT/etc/apk/cache"
  # /etc/apk/repositories itself is written by the Makefile (ALPINE_VERSION), so there is one source of truth
  python3 "$ROOT/tools/mkpacks.py" --keys-only --alpine "$ALPINE_VERSION" --out "$OUT/etc/apk/keys" \
    || warn "could not fetch the Alpine signing keys: install them into /etc/apk/keys, or use 'apk --allow-untrusted'"
  : > "$OUT/lib/apk/db/installed"; : > "$OUT/lib/apk/db/triggers"; : > "$OUT/lib/apk/db/scripts.tar"
  mark apkcfg
}

# ---------------------------------------------------------------- ncurses (for nano)
build_ncurses() {
  done_ ncurses && return
  say "ncurses $NCURSES_VERSION"
  livelog ncurses
  export_flags
  tb=$(fetch "${NCURSES_URL:-https://ftp.gnu.org/gnu/ncurses/ncurses-$NCURSES_VERSION.tar.gz}")
  src=$(unpack "$tb" ncurses)
  (cd "$src" && ./configure --prefix="$PREFIX" --without-shared --without-debug --without-ada --without-cxx --without-cxx-binding \
      --without-manpages --without-progs --without-tests --enable-widec --without-gpm --disable-stripping --enable-overwrite \
      --with-default-terminfo-dir=/usr/share/terminfo --with-terminfo-dirs=/usr/share/terminfo:/etc/terminfo:/lib/terminfo \
      --with-fallbacks=linux,vt100,xterm,xterm-256color,screen,screen-256color && make -j"$JOBS" && make install.libs install.includes ) >"$WORK/ncurses.log" 2>&1 || { echo "build-deps: ncurses failed, last lines of $WORK/ncurses.log:" >&2; tail -40 "$WORK/ncurses.log" >&2; exit 1; }
  showlog ncurses
  mark ncurses
}

# ---------------------------------------------------------------- nano (latest)
build_nano() {
  done_ nano && return
  build_ncurses
  export_flags
  url=${NANO_URL:-}
  if [ -z "$url" ]; then
    v=${NANO_VERSION:-$(curl -fsSL https://www.nano-editor.org/dist/latest/ | grep -o 'nano-[0-9][0-9.]*\.tar\.xz' | sort -uV | tail -1 | sed 's/^nano-//; s/\.tar\.xz$//')}
    [ -n "$v" ] || { echo "build-deps: cannot determine the latest nano" >&2; return 1; }
    url=https://www.nano-editor.org/dist/latest/nano-$v.tar.xz
  fi
  say "nano ($url)"
  livelog nano
  tb=$(fetch "$url")
  src=$(unpack "$tb" nano)
  (cd "$src" && NCURSESW_CFLAGS="-I$PREFIX/include" NCURSESW_LIBS="-L$PREFIX/lib -lncursesw" \
      ./configure --prefix=/usr --sysconfdir=/etc --disable-nls --disable-speller --disable-libmagic --enable-utf8 \
      --disable-dependency-tracking && make -j"$JOBS" &&
      mkdir -p "$OUT/usr/bin" "$OUT/usr/share/nano" && install -m 755 -s src/nano "$OUT/usr/bin/nano" &&
      cp syntax/*.nanorc "$OUT/usr/share/nano/" 2>/dev/null; true ) >"$WORK/nano.log" 2>&1 || { echo "build-deps: nano failed, last lines of $WORK/nano.log:" >&2; tail -40 "$WORK/nano.log" >&2; exit 1; }
  [ -x "$OUT/usr/bin/nano" ] || return 1
  mkdir -p "$OUT/etc"
  { echo 'set tabsize 4'; echo 'include "/usr/share/nano/*.nanorc"'; } > "$OUT/etc/nanorc"
  showlog nano
  mark nano
}

# ---------------------------------------------------------------- fastfetch (latest)
build_fastfetch() {
  done_ fastfetch && return
  export_flags
  url=${FASTFETCH_URL:-}
  if [ -z "$url" ]; then
    v=${FASTFETCH_VERSION:-$(curl -fsSL https://api.github.com/repos/fastfetch-cli/fastfetch/releases/latest | sed -n 's/.*"tag_name": *"\([^"]*\)".*/\1/p' | head -1)}
    [ -n "$v" ] || { echo "build-deps: cannot determine the latest fastfetch" >&2; return 1; }
    url=https://github.com/fastfetch-cli/fastfetch/archive/refs/tags/$v.tar.gz
  fi
  say "fastfetch ($url)"
  livelog fastfetch-cfg fastfetch
  tb=$(fetch "$url")
  src=$(unpack "$tb" fastfetch)
  # Some fastfetch releases call ffDrmDetect*() from gpu_linux.c unconditionally, but declare/define them only when libdrm's
  # headers were found (FF_HAVE_DRM), which fails to compile when DRM is off or libdrm-dev is missing. Order of attempts:
  #   1. ENABLE_DRM=OFF   2. OFF + stubs for the missing ffDrmDetect* functions   3. ENABLE_DRM=ON (needs libdrm-dev)
  ff_stub() { # prototypes + "not supported" bodies, inserted before the first use in gpu_linux.c
    f=src/detection/gpu/gpu_linux.c
    grep -q 'TKOS-DRM-STUBS' "$f" && return 0
    { echo '/* TKOS-DRM-STUBS: libdrm detection disabled */'
      for fn in $(grep -o 'ffDrmDetect[A-Za-z0-9_]*' "$f" | sort -u); do
        echo "#define $fn(...) \"libdrm support disabled\""   # variadic macro: works for any signature
      done
      cat "$f"; } >"$f.new" && mv "$f.new" "$f"
  }
  ff_try() { # ff_try ON|OFF
    rm -rf build
    cmake -S . -B build -DCMAKE_BUILD_TYPE=MinSizeRel -DCMAKE_C_COMPILER="$CC" -DBUILD_SHARED_LIBS=OFF \
      -DCMAKE_EXE_LINKER_FLAGS="-static" -DCMAKE_C_FLAGS="-march=x86-64 -mtune=generic" -DBUILD_FLASHFETCH=OFF -DBUILD_TESTS=OFF \
      -DENABLE_VULKAN=OFF -DENABLE_WAYLAND=OFF -DENABLE_XCB_RANDR=OFF -DENABLE_XRANDR=OFF -DENABLE_DRM="$1" -DENABLE_GIO=OFF \
      -DENABLE_DCONF=OFF -DENABLE_DBUS=OFF -DENABLE_SQLITE3=OFF -DENABLE_RPM=OFF -DENABLE_IMAGEMAGICK6=OFF -DENABLE_IMAGEMAGICK7=OFF \
      -DENABLE_CHAFA=OFF -DENABLE_ZLIB=OFF -DENABLE_EGL=OFF -DENABLE_GLX=OFF -DENABLE_OPENCL=OFF -DENABLE_PULSE=OFF \
      -DENABLE_DDCUTIL=OFF -DENABLE_ELF=OFF -DENABLE_LIBZFS=OFF -DENABLE_FREETYPE=OFF >"$WORK/fastfetch-cfg.log" 2>&1 &&
      cmake --build build -j"$JOBS" --target fastfetch >"$WORK/fastfetch.log" 2>&1
  }
  (cd "$src" &&
   { ff_try OFF || { warn "fastfetch failed with ENABLE_DRM=OFF, retrying with stubs for the DRM detection"; ff_stub; ff_try OFF; } ||
     { warn "still failing, retrying with ENABLE_DRM=ON (needs libdrm-dev: sudo apt install libdrm-dev)"; ff_try ON; } ||
     { for l in fastfetch-cfg fastfetch; do tail -n 30 "$WORK/$l.log" >&2; done; exit 1; }; } &&
   mkdir -p "$OUT/usr/bin" && install -m 755 -s build/fastfetch "$OUT/usr/bin/fastfetch")
  [ -x "$OUT/usr/bin/fastfetch" ] || return 1
  showlog fastfetch-cfg fastfetch
  mark fastfetch
}

optional() { # optional NAME: a failure only skips the component unless STRICT=1
  if ! "build_$1"; then
    [ "${STRICT:-0}" = 1 ] && { echo "build-deps: $1 failed (STRICT=1)" >&2; exit 1; }
    warn "$1 could not be built; the image is built without it (see $WORK/$1*.log)"
  fi
}

# CA bundle for tkupdate's https (certificates are always verified); CA_BUNDLE=/path overrides the host's bundle
build_cacerts() {
  for f in "${CA_BUNDLE:-}" /etc/ssl/certs/ca-certificates.crt /etc/pki/tls/certs/ca-bundle.crt /etc/ssl/cert.pem; do
    [ -n "$f" ] && [ -s "$f" ] && { mkdir -p "$OUT/etc/ssl/certs"; cp "$f" "$OUT/etc/ssl/certs/ca-certificates.crt"; return 0; }
  done
  warn "no CA bundle found on this machine (install ca-certificates or set CA_BUNDLE=); tkupdate over https will not work"
}

[ -f "$ROOT/scripts/pkg.sh" ] && . "$ROOT/scripts/pkg.sh"
# optional packages: PKGS="lua htop ..." (from `make menuconfig` -> Packages, default none); custom recipes: CONFIG_PKG_CUSTOM / packages/custom/
PKGS=${PKGS-$(cd "$ROOT" && python3 tools/menuconfig.py --pkgs 2>/dev/null || true)}
PKG_CUSTOM_FILES=${PKG_CUSTOM_FILES-$(cd "$ROOT" && python3 tools/menuconfig.py --pkg-custom 2>/dev/null || true)}

COMPONENTS=${*:-musl busybox apk nano fastfetch}
for c in $COMPONENTS; do
  case $c in
    musl) build_musl; echo "$MUSLCC" ;;
    busybox) build_busybox ;;
    apk) build_apk; build_apk_config ;;
    nano) optional nano ;;
    fastfetch) optional fastfetch ;;
    zlib|openssl|ncurses|apk_config) "build_$c" ;;
    *) echo "build-deps: unknown component $c" >&2; exit 2 ;;
  esac
done
[ -z "$PKGS" ] || build_packages $PKGS
build_cacerts
say "done: $OUT"
[ -z "$MUSLCC" ] || printf '%s\n' "$MUSLCC" > "$DEPSDIR/musl-gcc.path"
