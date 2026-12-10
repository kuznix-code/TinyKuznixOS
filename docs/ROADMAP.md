# Roadmap (version stays 0.1.0 while the feature set below lands)

Done: UEFI boot, framebuffer console/desktop, full Linux syscall surface (docs/SYSCALLS.md), fork/exec/threads/signals, musl userland,
tkinit boot progress, tkfetch, PS/2 + xHCI USB input, 4 ISO variants in CI.

Next:
- Block devices (AHCI/NVMe/USB mass storage) and a real persistent filesystem (ext4/FAT) - rootfs is RAM-only today.
- Networking: virtio-net/e1000 + TCP/IP (AF_INET sockets currently return an error).
- USB hubs, EHCI fallback, I2C-HID touchpads (needs ACPI), keyboard layouts.
- SMP, copy-on-write fork, swap-less memory pressure handling.
- Other architectures (arm64, riscv64): see PORTING.md.
