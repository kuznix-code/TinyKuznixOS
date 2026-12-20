# Optional packages (buildroot-style)

`make menuconfig` -> **Packages** lists every recipe in `packages/` (libraries, graphics stack incl. **GTK 3**, languages,
utilities, networking). **Nothing is selected by default**; selected packages are built (with their dependencies) by
`make build-deps` into the same static rootfs as busybox/apk/nano/fastfetch, and shipped in the image.

```
make menuconfig            # Packages -> Utilities -> [*] htop
make build-deps            # builds musl, busybox, apk, nano, fastfetch, then the selected packages
PKGS="lua jq" make pkgs    # or pick packages on the command line
```

* `PKG_KIND=lib` packages install static libraries/headers into the build prefix for other packages; `app` packages install into the image under `/usr`.
* Versions/URLs can be overridden: `LUA_VERSION=5.4.6`, `GTK3_URL=/path/gtk-3.24.43.tar.xz`, `GDK_PIXBUF_URL=...` (name upper case, `-` -> `_`).
* A failing package is skipped with a warning (`STRICT=1` makes it fatal). Logs: `build/deps/amd64/work/pkg-NAME.log`.
* Marked **experimental** recipes are untested here (URLs and versions were written from memory): expect to adjust them.

## GTK 3

`gtk3` pulls in glib, pango, cairo, gdk-pixbuf, atk, libepoxy, fribidi, harfbuzz, freetype, fontconfig, expat, pixman, libpng, libffi, pcre2, zlib.
It is configured with the **Broadway** backend only (no X11/Wayland): the TinyKuznixOS kernel has no display server for GTK to use directly.
GTK is not designed to be linked statically (it loads modules with dlopen), so this recipe is a starting point, not a supported configuration.

## Custom packages

1. `make pkg-new NAME=mytool` writes `packages/custom/mytool.pkg` (any path listed in menuconfig -> Packages -> *Extra recipe files/directories* works too).
2. Edit it. A recipe is a shell file:

```sh
PKG_VERSION=1.0
PKG_URL='https://example.org/mytool-$PKG_VERSION.tar.xz'   # or PKG_GIT=URL PKG_REF=tag, or a local path
PKG_KIND=app
PKG_TYPE=autotools        # autotools | meson | cmake | custom
PKG_DEPS="zlib openssl"   # built first (zlib, openssl, ncurses are built in; anything else is another recipe)
PKG_OPTS="--without-x"
PKG_GROUP=Utilities
PKG_DESC="shown in menuconfig"
# PKG_TYPE=custom: pkg_build() { make -j"$JOBS" CC="$CC -static"; install -D mytool "$OUT/usr/bin/mytool"; }
```

Variables available in `pkg_build`: `$CC` (musl-gcc), `$CFLAGS`, `$JOBS`, `$PREFIX` (static libs), `$OUT` (image root), cwd = the source tree.

3. Re-open `make menuconfig`: it appears under *Custom packages*. `packages/custom/*` is ignored by git.

## beta4 additions
165 recipes now ship in `packages/`, grouped in menuconfig: Toolchain (binutils, gmp/mpfr/mpc/isl, gcc, make, bison, flex, autotools, gdb, tcc ...), Utilities, Networking, Libraries, Languages (python3, ruby, guile, luajit ...), System (dbus, polkit, elogind, openrc ...), Graphics (wayland, mesa, libinput ...) and GNOME (gtk4, libadwaita, mutter, gjs, gnome-shell, nautilus ...).
All new recipes are `PKG_EXPERIMENTAL=1`: their URLs and versions were not checked against the upstream servers. GCC, GDB and the GNOME stack build as recipes but cannot run on this kernel yet (fork/exec of large binaries, ptrace, DRM/KMS, Wayland, dynamic linking).
The compiler used to build them is chosen in menuconfig -> Toolchain (gcc or clang); see `scripts/toolchain.sh`.
