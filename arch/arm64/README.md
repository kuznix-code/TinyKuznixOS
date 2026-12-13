# arm64 port (initial - UEFI stub only, server only)

Status: `make ARCH=arm64` builds `build/arm64/BOOTAA64.EFI`, a freestanding AArch64 UEFI application (`efi_stub.c`) that prints
a banner, the firmware vendor and the RAM in the UEFI memory map, then powers off. `make ARCH=arm64 run` boots it under
`qemu-system-aarch64` + edk2 (`qemu-efi-aarch64`). **The kernel itself is not ported** - it still needs, per
[docs/PORTING.md](../../docs/PORTING.md): MMU/page tables, exception vectors + SVC entry, GICv2/v3, generic timer, PL011/virtio
console, the asm-generic syscall table, an AArch64 ELF loader, NEON state save, and an aarch64 musl for userland.
Alpine rootfs for this arch: `scripts/fetch-rootfs.sh arm64` (CI fetches it as a smoke test). Not verified on real hardware.
