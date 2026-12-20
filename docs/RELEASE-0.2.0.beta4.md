# TinyKuznixOS 0.2.0.beta4

- **Foreign syscall ABIs**: Windows (PE64, NT services + Win32 shim), Darwin (BSD + Mach traps, Mach-O), Zircon, FreeBSD, OpenBSD, NetBSD. See [ABI.md](ABI.md) for what works and what does not. New `tkabi` tool, syscalls 1040/1041, `/usr/share/abitests`.
- **Toolchain selection for building dependencies**: `make menuconfig` -> Toolchain, or `DEPS_CC=gcc|clang`. The toolchain for an architecture is `clang --target=[arch]-pc-linux-gnu` or `[arch]-pc-linux-gnu-gcc` (`DEPS_TARGET` overrides). musl stays the libc (`scripts/toolchain.sh`).
- **135 new package recipes** (165 in total): GCC/binutils stack, build tools, languages, networking, libraries, and a GNOME stack up to gnome-shell. All are marked experimental: URLs/versions could not be fetched from the build sandbox, and the GNOME shell cannot run yet (no DRM/KMS, Wayland or dynamic linking).
- Not verified by running: no QEMU boot test, no musl/package builds were possible in the authoring environment.
