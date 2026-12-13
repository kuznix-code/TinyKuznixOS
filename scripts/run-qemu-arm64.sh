#!/bin/sh
# run-qemu-arm64.sh BOOTAA64.EFI - boot the arm64 stub under qemu-system-aarch64 + edk2 (needs qemu-system-arm, qemu-efi-aarch64)
set -e
EFI=${1:-build/arm64/BOOTAA64.EFI}
FW=${AAVMF:-/usr/share/AAVMF/AAVMF_CODE.fd}
[ -f "$FW" ] || { echo "edk2 firmware not found ($FW); apt install qemu-efi-aarch64 or set AAVMF=" >&2; exit 1; }
D=$(mktemp -d); mkdir -p "$D/EFI/BOOT"; cp "$EFI" "$D/EFI/BOOT/BOOTAA64.EFI"
exec qemu-system-aarch64 -M virt -cpu cortex-a72 -m 512 -nographic -bios "$FW" -drive file=fat:rw:"$D",format=raw,if=virtio -nic none -no-reboot
