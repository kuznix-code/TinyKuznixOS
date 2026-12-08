# riscv64 port (not implemented yet)

Status: **stub**. The kernel currently only runs on amd64. Porting needs the pieces listed in
[docs/PORTING.md](../../docs/PORTING.md): boot entry, MMU setup, trap/syscall entry, user-mode entry, timer, input.
Alpine rootfs for this arch: `scripts/fetch-rootfs.sh riscv64`.
