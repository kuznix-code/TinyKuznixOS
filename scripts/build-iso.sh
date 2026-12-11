#!/bin/sh
# build-iso.sh BOOTX64.EFI initrd.tar out.iso [tkkernel.bin]
# Hybrid ISO: UEFI (El Torito EFI image + GPT ESP for dd to USB) and, when tkkernel.bin is given, legacy BIOS
# (GRUB i386-pc + multiboot2; El Torito for CDs, GRUB hybrid MBR for USB sticks).
set -e
EFI=$1; INITRD=$2; ISO=$3; KERNEL=$4
GRUBLIB=${GRUBLIB:-/usr/lib/grub/i386-pc}
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
need=$(( ($(stat -c %s "$EFI") + $(stat -c %s "$INITRD")) / 1048576 + 4 ))
[ $need -lt 6 ] && need=6
truncate -s ${need}M "$W/efiboot.img"
mkfs.fat -n TKESP "$W/efiboot.img" >/dev/null
mmd -i "$W/efiboot.img" ::/EFI ::/EFI/BOOT
mcopy -i "$W/efiboot.img" "$EFI" ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$W/efiboot.img" "$INITRD" ::/initrd.tar
mkdir -p "$W/iso"
cp "$W/efiboot.img" "$W/iso/efiboot.img"

if [ -n "$KERNEL" ]; then
  command -v grub-mkimage >/dev/null || { echo "grub-mkimage not found (apt install grub-pc-bin grub-common)" >&2; exit 1; }
  [ -f "$GRUBLIB/boot_hybrid.img" ] || { echo "$GRUBLIB/boot_hybrid.img missing (apt install grub-pc-bin)" >&2; exit 1; }
  mkdir -p "$W/iso/boot/grub"
  cp "$KERNEL" "$W/iso/boot/tkkernel.bin"
  cp "$INITRD" "$W/iso/boot/initrd.tar"
  cat > "$W/iso/boot/grub/grub.cfg" <<'CFG'
set timeout=0
set default=0
set gfxmode=1280x800x32,1024x768x32,auto
set gfxpayload=keep
insmod all_video
menuentry "TinyKuznixOS 0.1.0" {
    multiboot2 /boot/tkkernel.bin
    module2 /boot/initrd.tar initrd
    boot
}
CFG
  MODS="biosdisk iso9660 multiboot2 normal configfile boot echo all_video vbe vga video_bochs video_cirrus"
  grub-mkimage -O i386-pc-eltorito -p /boot/grub -o "$W/iso/boot/grub/eltorito.img" $MODS
  BIOSOPT="-b boot/grub/eltorito.img -no-emul-boot -boot-load-size 4 -boot-info-table --grub2-boot-info --grub2-mbr $GRUBLIB/boot_hybrid.img -eltorito-alt-boot"
else
  BIOSOPT=""
fi

xorriso -as mkisofs -iso-level 3 -R -J -V TINYKUZNIXOS \
  $BIOSOPT -e efiboot.img -no-emul-boot \
  -append_partition 2 0xef "$W/efiboot.img" -appended_part_as_gpt \
  -o "$ISO" "$W/iso" 2>"$W/xorriso.log" >/dev/null || { cat "$W/xorriso.log" >&2; exit 1; }
echo "built $ISO ($(stat -c %s "$ISO") bytes)"
