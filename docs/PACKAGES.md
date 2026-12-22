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

## Desktops and applications (added after beta4)
New menuconfig groups: **XFCE** (4.20, `xfce4` meta package), **LXDE** (`lxde`), **LXQt** (2.1, `lxqt`), **KDE** (Qt 6.8, Frameworks 6.9, Plasma 6.2, Gear 24.12, `kde-plasma`), **Trinity** (R14.1.3, `trinity`), **X11** (X.org server and client libraries), and **Applications**: Firefox (with nss, nspr, rust, node, cbindgen), LLVM/Clang/LLD, VLC, FFmpeg (already present) with x264/x265/lame/libvpx/dav1d/libass, LibreOffice, GIMP (babl, gegl, gexiv2, exiv2), Kdenlive (mlt, frei0r), Audacity (wxWidgets, portaudio, libsoxr).
Selecting a meta package builds all of its dependencies in order (the dependency graph was checked: no missing recipes, no cycles).

Caveats, stated plainly:
- Every recipe is `PKG_EXPERIMENTAL=1`: URLs and versions were not checked (the authoring sandbox could not reach the upstream servers) and none of them has been built.
- The recipes build everything static (`--disable-shared`, `BUILD_SHARED_LIBS=OFF`). Qt/KDE, GTK desktops, Firefox and LibreOffice expect shared libraries and plugins, so many will need per-package fixes.
- None of the desktops can run yet: the kernel has no dynamic loader, DRM/KMS or Wayland, and X.org would only have a framebuffer and evdev. GIMP 2.10 formally needs GTK 2, which is not packaged.
- `llvm`, `firefox`, `libreoffice`, `nss` and friends use a custom `pkg_build`; they are plausible first drafts, not tested recipes.

## Cross toolchains (132 recipes)
Group **Cross toolchains**: `cross-<triple>` builds binutils plus a stage-1 GCC 14.2 (`scripts/cross.sh`) into `/usr` with the program prefix `<triple>-`.
- `<arch>-linux-gnu` (28 architectures), `<arch>-linux-musl` (21), `<arch>-elf` bare metal (45, incl. avr, msp430, riscv, arm, m68k, rx, v850 ...)
- FreeBSD (9), NetBSD (12), OpenBSD (9) triples, and `x86_64-w64-mingw32` / `i686-w64-mingw32`.
- Scope: compilers for freestanding code and the first stage of a full toolchain. No C library is built (build glibc/musl/BSD libc with the result), and Darwin is absent because upstream GCC does not target it.
- Untested: not one of them was built. The architecture lists come from what GCC's `config.gcc` supports as far as I know; some triples may be rejected by GCC 14 (e.g. ia64, bfin, epiphany, nds32le were deprecated or removed in parts of the 14/15 series) and will fail at `configure`. The BSD/NetBSD/OpenBSD entries do not pretend to be sysroot-complete.

## Waydroid and popular applications
Groups **Waydroid** (waydroid, lxc, nftables, libgbinder, python-gbinder ...) and **Top apps** (mpv, OBS, Inkscape, Krita, Blender, darktable, HandBrake, qBittorrent, Transmission, KeePassXC, GnuPG, Neovim, Emacs, QEMU, Wine, Godot, OpenTTD, SuperTuxKart, Evince, GParted, CUPS, PostgreSQL, MariaDB, Redis, PHP, Podman, Go/Rust/OpenJDK, ripgrep, fd, bat, fzf ...).
- **Waydroid will not run**: it needs LXC, binder/ashmem, namespaces, cgroups, a Wayland compositor and an Android system image (not packaged). The recipes only install the userland. The same goes for Podman and Wine here.
- "Top apps" is my reading of the request: a list of popular open-source applications. Tell me which ones you actually want and I will trim or add.
- All recipes are experimental and unbuilt; URLs and versions are unchecked.

## AI tools, ArtCraft and Darling
Group **AI tools**: `opencode` (anomalyco/opencode, v2.2.7 was the newest release I could see, from a Nov 2026 page; override with `OPENCODE_VERSION`), `opencode-extra`, `claude-desktop-extra` (patrickjaja/claude-desktop-extra). Group **ArtCraft**: photocraft, vectorcraft, filmcraft, lightcraft, printcraft, effectcraft, designcraft. Group **Compatibility**: `darling` (v0.1.20260608).
Uncertain bits: the ArtCraft repo/build, which project "opencode-extra" means (I picked crueber/opencode-extras), and the claude-desktop-extra layout are guesses, and the install steps are stubs. None of these can run on this kernel (Electron/GUI/dynamic linking; Darling needs a Mach kernel module).

`fla2anim` (kuznix-code/fla2anim v0.1.2, pure Python + Pillow) and `anicraft` (storytold/anicraft, Rust, early alpha) are in group ArtCraft. fla2anim's recipe follows its pyproject; anicraft's repo was not inspected, so its `cargo install` line is a guess and it builds from `main`. Neither has been built here.

## Importing from Void Linux
    git clone --depth 1 https://github.com/void-linux/void-packages /path/to/void-packages
    python3 tools/importvoid.py /path/to/void-packages [MAX]
This replaces earlier imported recipes. Templates are parsed as text, never executed. Imported recipes are untested.

## beta5 additions
`tools/genrecipes.py` writes the toolchain, compiler-version, classic-desktop and tool recipes (re-run it after editing its tables; hand-written recipes are never overwritten). See `docs/RELEASE-0.2.0.beta5.md` for the list and limits.
