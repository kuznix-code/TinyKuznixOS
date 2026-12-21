# TinyKuznixOS 0.2.0.beta5 - toolchains, compiler versions, classic desktops, new wallpapers

> **Status:** beta. The new package recipes are **unbuilt and experimental**: versions and URLs were not checked against the upstream servers.

## What's new
- **Cross toolchains:** 84 more GCC targets (uClibc, more Linux ABIs, bare metal, Solaris/illumos, Hurd, Haiku, RTEMS, DJGPP, VxWorks, ...).
- **Clang targets:** 55 `<triple>-clang` wrappers (Apple, Windows/UEFI, WebAssembly, BSD, consoles, GPU ...). No headers or libc are included.
- **Android:** `<triple><api>-clang` for aarch64, armv7a, i686, x86_64 (API 21-35) and riscv64 (35) from NDK r28b, plus API 14-19 arm/armv7a/i686/mipsel and 21-27 mips64el from NDK r16b. `android-toolchains-all` selects them all.
- **GCC** 16, 15, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4.9-4.3 and 2.95.3 as `gcc-N`, next to the default GCC 14.
- **LLVM / clang** 22, 21, 20, 18-9 as `llvm-N` / `clang-N`, next to the default LLVM 19.
- **Desktops:** `kde5`, `kde4`, `gnome2`, `mate`, `cinnamon-desktop-full`, `xfce3`, `xfce-4-4`.
- **Distrobox**, plus more developer tools and applications.
- **15 Python-generated wallpapers** (`py-*.jpg`, `tools/genwall.py`); `bfdi-tpot-cast` is renamed to `bfdi-classic-2` and `bfdi-objects` to `ii-cast-win11`.
- Recipes above are written by `tools/genrecipes.py`.

## Fixed
- `llvm` recipe: the missing `cmake` command; it now builds all targets (needed by the clang wrappers).
- `gcc` recipe: source URL.
- Package names containing dots work in `scripts/pkg.sh` and menuconfig.
- Settings shows up to 64 wallpapers (was 32).

## Limits
- Compilers are large glibc/musl programs: TinyKuznixOS cannot run most of them yet, and the official Android NDK binaries are not used (only its sysroot).
- Old GCC and LLVM releases may need patches to build with a modern host compiler.
- Distrobox needs podman, namespaces and cgroups, which the kernel lacks.
