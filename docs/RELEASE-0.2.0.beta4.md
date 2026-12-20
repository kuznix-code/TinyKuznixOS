# TinyKuznixOS 0.2.0.beta4 - foreign syscall ABIs and 640+ package recipes

> **Status:** beta. The kernel compiles warning-free and links to `BOOTX64.EFI`, but it was **not boot-tested** (the authoring environment had no QEMU). The package recipes are **unbuilt and experimental**.

## What's new

### Foreign syscall ABIs
Every process now has an ABI personality (`task->abi`), chosen at `execve` from the image. The kernel translates foreign system calls to its Linux implementation.

| ABI | Detected from | Notes |
|---|---|---|
| Windows | PE32+ x86-64 (`MZ`) | Windows 10/11 x64 NT service numbers (18 services: files, memory, time, exit) plus a kernel-side Win32 shim (kernel32/msvcrt subset: console I/O, heap, VirtualAlloc, files, time, mini `printf`) |
| Darwin | Mach-O x86-64 | BSD syscalls plus Mach traps (vm_*, ports as stubs, timebase) |
| Zircon | ELF with a Fuchsia/Zircon `PT_NOTE` | TinyKuznixOS-private numbering (`TKZX_*`) |
| FreeBSD / OpenBSD / NetBSD | ELF `EI_OSABI` 9 / 12 / 2 or `PT_NOTE` vendor | ~70 syscalls each: errno, flag, signal, clock, rlimit and `struct stat` translation |

- BSD/Darwin tables are **generated from upstream sources** (`syscalls.master`, XNU `syscall_sw.c`, headers, the NT service table) by `tools/genabi.py`.
- New `tkabi` tool (`tkabi --list`, `tkabi ABI PROGRAM`) and syscalls 1040 (set ABI hint) / 1041 (get ABI).
- Hand-assembled test programs in `/usr/share/abitests` (`run.sh` prints PASS/FAIL per ABI).
- Each ABI can be switched off in menuconfig ("Foreign syscall ABIs").
- Limits: static/freestanding binaries only (no ntdll/kernel32 DLLs, no dyld, no rtld); no signal-handler delivery, sockets, directory reads or threads for non-Linux personalities; Zircon has no handle table. See `docs/ABI.md`.

### 640+ package recipes (`make menuconfig` -> Packages)
- **Toolchain:** binutils, gmp/mpfr/mpc/isl, GCC 14, make, bison, flex, autotools, gdb, LLVM/Clang/LLD, tcc, nasm, cmake-less build helpers.
- **132 cross toolchains:** `<arch>-linux-gnu` (28), `<arch>-linux-musl` (21), `<arch>-elf` bare metal (45), FreeBSD (9), NetBSD (12), OpenBSD (9), MinGW-w64 (2). Stage-1 compilers (no libc).
- **Desktops:** XFCE 4.20, LXDE, LXQt 2.1, KDE (Qt 6.8, Frameworks 6.9, Plasma 6.2, Gear 24.12), Trinity R14.1.3, GNOME up to gnome-shell; meta packages `xfce4`, `lxde`, `lxqt`, `kde-plasma`, `trinity`.
- **Applications:** Firefox, VLC, FFmpeg, LibreOffice, GIMP, Kdenlive, Audacity, mpv, OBS, Inkscape, Krita, Blender, darktable, qBittorrent, KeePassXC, GnuPG, Neovim, Emacs, QEMU, Wine, Godot, PostgreSQL, MariaDB, Redis, Go, Rust, OpenJDK and more.
- **Also:** Waydroid (+ LXC, nftables, libgbinder), OpenCode, claude-desktop-extra, Darling, the ArtCraft apps, AniCraft and fla2anim.
- X11 libraries and the X.org server, Wayland, Mesa, libinput, D-Bus, polkit, elogind, OpenRC.
- New group-aware menuconfig entries and `docs/PACKAGES.md`. The dependency graph was checked: no missing recipes, no cycles.

### Other
- Version bumped to **0.2.0.beta4** everywhere (kernel, boot banners, installer, ISO, motd, os-release).
- Dependencies are still built with gcc + musl-gcc.
- `scripts/pkg.sh` accepts URL-less meta packages; `scripts/cross.sh` builds the cross toolchains.

## Read this first
- **Boot-test pending.** Run `/usr/share/abitests/run.sh` on a real boot or QEMU and report failures.
- **Recipes are unverified.** URLs and versions were not checked against upstream and nothing was built. Several recipes are best guesses (marked in `docs/PACKAGES.md`): ArtCraft apps, AniCraft, opencode-extra, claude-desktop-extra.
- **Many packages cannot run yet.** The kernel has no dynamic loader, DRM/KMS, Wayland, namespaces or cgroups, so the desktops, Waydroid, Wine, Podman and Darling install at best.
- Static-only recipes (`--disable-shared`) will need per-package fixes for Qt/KDE, GTK desktops, Firefox and LibreOffice.

## Files
`docs/ABI.md`, `docs/PACKAGES.md`, `docs/SYSCALLS.md`, `tools/genabi.py`, `tools/mkabitests.py`, `scripts/cross.sh`.
