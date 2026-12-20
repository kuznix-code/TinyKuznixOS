# TinyKuznixOS 0.2.0.beta4 - foreign syscall ABIs and 600+ package recipes

## Highlights
- **Foreign syscall ABIs** (per-process personality, chosen at `exec`): Windows (PE64: NT services + a Win32 shim), Darwin (BSD + Mach traps, Mach-O), Zircon, FreeBSD, OpenBSD, NetBSD. Static/freestanding binaries only. New `tkabi` tool, syscalls 1040/1041, test programs in `/usr/share/abitests`. Details and limits: [docs/ABI.md](ABI.md).
- **Syscall tables generated from upstream sources** (`tools/genabi.py`), not typed from memory.
- **650+ package recipes** (`make menuconfig` -> Packages): GCC/binutils stack, 132 cross toolchains (linux-gnu/musl, bare-metal elf, FreeBSD/NetBSD/OpenBSD, MinGW), XFCE, LXDE, LXQt, KDE, Trinity, GNOME up to gnome-shell, Firefox, LLVM, VLC, LibreOffice, GIMP, Kdenlive, Audacity, Waydroid, OpenCode, Darling, fla2anim, AniCraft and more.
- Dependencies are built with gcc + musl-gcc (unchanged).

## Read this first
- **Not boot-tested.** The kernel compiles warning-free and links, but the authoring environment had no QEMU. Run `/usr/share/abitests/run.sh` on a real boot.
- **Package recipes are experimental and unbuilt.** URLs/versions were not checked against upstream. The desktops, Waydroid, Wine and Darling cannot run yet (no dynamic loader, DRM/KMS, Wayland, namespaces or cgroups).
- Foreign ABIs: no dynamic linking, signal handlers, sockets or threads for non-Linux personalities.
