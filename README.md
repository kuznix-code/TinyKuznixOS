# TinyKuznixOS

A very small, **non-Linux** kernel with a **Linux syscall compatibility shim**, a built-in framebuffer desktop,
and a UEFI boot path. Rootfs target: Alpine Linux 3.25 (musl). Early prototype: **amd64 works**, other arches are stubs.

```
make            # build build/amd64/tinykuznixos-amd64.iso   (clang, lld, gcc, python3, mtools, dosfstools, xorriso)
make run        # boot it in QEMU with OVMF (needs qemu-system-x86_64 + ovmf)
```
Headless: `scripts/run-qemu.sh build/amd64/tinykuznixos-amd64.iso -display none -serial stdio`.
Write to USB: `dd if=build/amd64/tinykuznixos-amd64.iso of=/dev/sdX bs=4M` (UEFI only; needs PS/2-style input, see docs/ROADMAP.md).

Layout: `src/arch/x86_64` (UEFI loader, CPU), `src/core` (mm, syscall shim, main), `src/fs` (tar, ELF loader), `src/gui`,
`src/drivers`, `userland/` (tksh, hello, gfxdemo - raw Linux-ABI programs), `rootfs-overlay/` (files copied into the initrd),
`scripts/` (ISO, QEMU, Alpine fetch). Boot config: `/etc/tk.conf` (`gui=1|0`, `init=`).

Desktop is optional: set `gui=0` in `rootfs-overlay/etc/tk.conf` for a full-screen console.
Extensions: syscall 1000 fb_info, 1001 fb_blit, 1002 nonblocking key read.
See docs/ROADMAP.md for what is and isn't done. License: MIT (font data derived from DejaVu Sans Mono, Bitstream Vera license).
