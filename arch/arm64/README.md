# arm64 port (initial - boot path only, server only)

`make ARCH=arm64` builds `build/arm64/BOOTAA64.EFI` (`boot.c`, independent of the x86-specific `src/tk.h`);
`make ARCH=arm64 run` boots it under `qemu-system-aarch64 -M virt` + edk2 (`apt install qemu-system-arm qemu-efi-aarch64`).

Implemented (verified under QEMU virt, cortex-a72):
- UEFI entry, `ExitBootServices`, own 256 KiB kernel stack
- PL011 serial console (address from the firmware's device tree `arm,pl011` node, default 0x09000000)
- ARM generic timer counter (`cntpct_el0`): `uptime_us()`, `udelay()`
- physical memory: frame allocator over the UEFI conventional-memory map (alloc/free self-test)
- MMU takeover at EL1: own identity page tables (1 GiB blocks: device vs normal write-back), MAIR/TCR/SCTLR
- EL1 exception vectors with register save/restore, ESR/ELR/FAR dump, SVC round trip (the future syscall entry)
- power off via UEFI ResetSystem / PSCI

Not done: GIC + timer interrupts, scheduler/tasks, user mode (EL0) + asm-generic syscall table, AArch64 ELF loader, VFS/initrd,
virtio drivers, EL2-entered firmware (MMU/vectors are skipped there), 1 GiB blocks that mix RAM and MMIO on real hardware,
an aarch64 musl userland. See [docs/PORTING.md](../../docs/PORTING.md). Alpine rootfs: `scripts/fetch-rootfs.sh arm64`.
