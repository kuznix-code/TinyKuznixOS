#!/bin/sh
# build-iso.sh BOOTX64.EFI initrd.tar out.iso  - UEFI-only ISO (El Torito EFI image + GPT ESP for dd to USB)
set -e
EFI=$1; INITRD=$2; ISO=$3
W=$(mktemp -d)
need=$(( ($(stat -c %s "$EFI") + $(stat -c %s "$INITRD")) / 1048576 + 4 ))
[ $need -lt 6 ] && need=6
truncate -s ${need}M "$W/efiboot.img"
mkfs.fat -n TKESP "$W/efiboot.img" >/dev/null
mmd -i "$W/efiboot.img" ::/EFI ::/EFI/BOOT
mcopy -i "$W/efiboot.img" "$EFI" ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$W/efiboot.img" "$INITRD" ::/initrd.tar
mkdir -p "$W/iso"
cp "$W/efiboot.img" "$W/iso/efiboot.img"
xorriso -as mkisofs -iso-level 3 -R -J -V TINYKUZNIXOS \
  -e efiboot.img -no-emul-boot \
  -append_partition 2 0xef "$W/efiboot.img" -appended_part_as_gpt \
  -o "$ISO" "$W/iso" >/dev/null 2>&1
rm -rf "$W"
echo "built $ISO ($(stat -c %s "$ISO") bytes)"
