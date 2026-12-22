# scripts/pkg.sh - buildroot-style package builder, sourced by scripts/build-deps.sh (uses its fetch/unpack/say/warn/export_flags).
#
# A package is a shell file  packages/<name>.pkg  (or packages/custom/<name>.pkg, or any path listed in CONFIG_PKG_CUSTOM):
#   PKG_VERSION=1.2.3                      version, substituted into PKG_URL as $PKG_VERSION
#   PKG_URL='https://.../x-$PKG_VERSION.tar.xz'   source tarball (or a local path / file://), or  PKG_GIT=URL  [PKG_REF=tag]
#   PKG_DEPS="zlib libffi"                 packages built first (zlib, openssl, ncurses are built-in)
#   PKG_KIND=lib|app                       lib: static libs/headers go to the build prefix (for other packages)
#                                          app: installed into the image (/usr/...)
#   PKG_TYPE=autotools|meson|cmake|custom  how to build (custom: define pkg_build, $SRC is the source dir)
#            also: makefile|configure|qmake|go|cargo|python (go/cargo/pip use the build machine's toolchain; PKG_GOPKG=./cmd/x)
#   PKG_SHA256=hex                         checked against the download
#   PKG_OPTS="--without-foo"               extra configure/meson/cmake options
#   PKG_DESC="text"  PKG_GROUP="Libraries" PKG_EXPERIMENTAL=1   shown by menuconfig
# <NAME>_URL / <NAME>_VERSION in the environment override a recipe (NAME upper case, - -> _).
PKGDIRS="$ROOT/packages $ROOT/packages/custom"

[ -f "${ROOT:-.}/scripts/cross.sh" ] && . "${ROOT:-.}/scripts/cross.sh"
pkg_file() { # NAME -> path of its recipe
  for d in $PKGDIRS; do [ -f "$d/$1.pkg" ] && { echo "$d/$1.pkg"; return 0; }; done
  for f in ${PKG_CUSTOM_FILES:-}; do [ "$(basename "$f" .pkg)" = "$1" ] && { echo "$f"; return 0; }; done
  return 1
}
pkg_load() { # NAME: (re)load a recipe into the current shell
  unset PKG_VERSION PKG_URL PKG_GIT PKG_REF PKG_DEPS PKG_KIND PKG_TYPE PKG_OPTS PKG_DESC PKG_GROUP PKG_EXPERIMENTAL PKG_SHA256 PKG_GOPKG; unset -f pkg_build 2>/dev/null || true
  PKG_KIND=lib; PKG_TYPE=autotools
  f=$(pkg_file "$1") || { echo "build-deps: no recipe for package '$1' (looked in $PKGDIRS)" >&2; return 1; }
  . "$f"
  u=$(echo "$1" | tr 'a-z.-' 'A-Z__')
  nv=$(printenv "${u}_VERSION" || true)   # only real environment variables: bash sets BASH_VERSION itself
  [ -z "$nv" ] || { PKG_URL=${PKG_URL//$PKG_VERSION/$nv}; PKG_VERSION=$nv; unset PKG_SHA256; }
  ov=$(printenv "${u}_URL" || true); [ -z "$ov" ] || { PKG_URL=$ov; unset PKG_SHA256; }
}
PKG_DONE=" "
build_pkg() { # NAME
  case " $PKG_DONE " in *" $1 "*) return 0 ;; esac
  case $1 in zlib|openssl|ncurses) "build_$1"; PKG_DONE="$PKG_DONE$1 "; return 0 ;; esac
  deps=$( pkg_load "$1" && echo "${PKG_DEPS:-}" ) || return 1
  PKG_DONE="$PKG_DONE$1 "           # (also guards against dependency cycles)
  for d in $deps; do build_pkg "$d" || return 1; done
  done_ "pkg-$1" && return 0
  ( set -e
    pkg_load "$1"; export_flags
    say "package $1 ${PKG_VERSION:-} (${PKG_KIND}, ${PKG_TYPE})${PKG_EXPERIMENTAL:+  [experimental: untested recipe]}"
    L=$WORK/pkg-$1.log; livelog "pkg-$1"
    if [ -n "${PKG_GIT:-}" ]; then
      SRC=$WORK/pkg-$1; rm -rf "$SRC"; git clone -q --depth 1 ${PKG_REF:+--branch "$PKG_REF"} "$PKG_GIT" "$SRC"
    elif [ -z "${PKG_URL:-}" ]; then   # meta package: nothing to download, pkg_build only has the dependencies to wait for
      SRC=$WORK/pkg-$1; mkdir -p "$SRC"
    else
      tb=$(fetch "$PKG_URL" "$1-$(basename "$PKG_URL")") || { echo "package $1: download failed" >&2; exit 1; }
      if [ -n "${PKG_SHA256:-}" ]; then
        echo "$PKG_SHA256  $tb" | sha256sum -c --quiet - >&2 || { echo "package $1: checksum mismatch, removing $tb" >&2; rm -f "$tb"; exit 1; }
      fi
      SRC=$(unpack "$tb" "pkg-$1") || { echo "package $1: cannot unpack $tb" >&2; exit 1; }
    fi
    if [ "$PKG_KIND" = lib ]; then PFX=$PREFIX; DEST=; else PFX=/usr; DEST=$OUT; fi
    cd "$SRC"
    {
      if type pkg_build >/dev/null 2>&1; then pkg_build
      else case $PKG_TYPE in   # steps are chained with && : `set -e` has no effect inside this `( ) && mark` context
        autotools) { [ -x configure ] || { [ -x autogen.sh ] && ./autogen.sh || autoreconf -fi; }; } &&
                   ./configure --prefix="$PFX" --disable-shared --enable-static ${PKG_OPTS:-} &&
                   make -j"$JOBS" && make install ${DEST:+DESTDIR=$DEST} ;;
        meson)     meson setup build --prefix="$PFX" --libdir=lib --buildtype=minsize --default-library=static ${PKG_OPTS:-} &&
                   ninja -C build && DESTDIR=$DEST ninja -C build install ;;
        cmake)     cmake -S . -B build -DCMAKE_BUILD_TYPE=MinSizeRel -DCMAKE_C_COMPILER="$CC" -DCMAKE_INSTALL_PREFIX="$PFX" \
                     -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_SHARED_LIBS=OFF -DCMAKE_EXE_LINKER_FLAGS=-static ${PKG_OPTS:-} &&
                   cmake --build build -j"$JOBS" && DESTDIR=$DEST cmake --install build ;;
        makefile)  make -j"$JOBS" CC="$CC" PREFIX="$PFX" && make install CC="$CC" PREFIX="$PFX" ${DEST:+DESTDIR=$DEST} ;;
        configure) ./configure --prefix="$PFX" ${PKG_OPTS:-} && make -j"$JOBS" && make install ${DEST:+DESTDIR=$DEST} ;;
        qmake)     qmake PREFIX="$PFX" ${PKG_OPTS:-} && make -j"$JOBS" && make install INSTALL_ROOT="$DEST" ;;
        go)        mkdir -p "$DEST$PFX/bin" &&
                   for p in ${PKG_GOPKG:-.}; do CGO_ENABLED=0 go build -trimpath -ldflags="-s -w" -o "$DEST$PFX/bin/" "$p" || exit 1; done ;;
        cargo)     cargo install --path . --root "$DEST$PFX" ${PKG_OPTS:-} ;;
        python)    python3 -m pip install --no-deps --root="$DEST" --prefix="$PFX" ${PKG_OPTS:-} . ;;
        *) echo "package $1: PKG_TYPE=custom needs a pkg_build function" >&2; exit 1 ;;
      esac; fi
    } >>"$L" 2>&1 || { showlog "pkg-$1"; echo "build-deps: package $1 failed, last lines of $L:" >&2; tail -n 40 "$L" >&2; exit 1; }
    [ "$PKG_KIND" = app ] && for b in "$OUT"/usr/bin/* "$OUT"/usr/sbin/*; do [ -f "$b" ] && strip "$b" 2>/dev/null || true; done
    showlog "pkg-$1"
  ) && mark "pkg-$1"
}
build_packages() { # NAME... : an unbuildable package only skips itself unless STRICT=1
  for p in "$@"; do
    build_pkg "$p" || { [ "${STRICT:-0}" = 1 ] && { echo "build-deps: package $p failed (STRICT=1)" >&2; exit 1; }
                        warn "package $p could not be built; the image is built without it (see $WORK/pkg-$p.log)"; }
  done
}
