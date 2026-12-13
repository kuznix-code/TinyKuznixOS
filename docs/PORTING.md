# Porting TinyKuznixOS to another architecture

The portable parts are `src/core/{klib,mm,syscalls,main}.c`, `src/fs/*`, `src/gui/gui.c` (framebuffer only).
Everything machine-specific lives under `src/arch/<arch>/` plus `src/drivers/input.c` (PS/2) and the few x86 asm bits in `klib.c`.

Per-arch checklist:
1. Boot entry (UEFI PE/COFF app: `efi.c` shows memory map, GOP, ESP initrd load, ExitBootServices; legacy BIOS: `bios.c` multiboot2 entry under GRUB). Both fill `struct bootinfo` and call `kmain`; shared code is in `boot.c`.
2. MMU: identity kernel map + 4 KiB user window (`vm_*` in `mm.c`, currently x86_64 4-level tables).
3. Trap/syscall entry building `struct sysregs`; Linux syscall *numbers and register ABI differ per arch*
   (`syscalls.c` uses the x86_64 table; arm64/riscv64 use the asm-generic table, i686/armv7 their own).
4. User-mode entry/exit (`tk_run_user`, `tk_exit_to_kernel`), time source, input (USB HID or virtio-input), poweroff.
5. Build target in the Makefile (`ARCH=`) and a toolchain triple.

Targets: arm64 (aarch64-unknown-windows / efi): initial boot path only (`make ARCH=arm64`, arch/arm64/: serial, timer, memory, MMU, vectors), rest of the kernel not ported; i686: initial 32-bit boot path only (`make ARCH=i686`, arch/i686/), rest of the kernel not ported; riscv64, armv7 - not started.
