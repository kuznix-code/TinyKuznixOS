#!/bin/sh
# build-grub-hdd.sh OUTDIR - GRUB (i386-pc) images for installing to a hard disk with a BIOS boot partition:
#   OUTDIR/boot.img  (MBR boot code, patched by tkinstall)   OUTDIR/core.img  (core image with everything embedded)
# core.img embeds a tiny config that finds the ESP by searching for /tkkernel.bin, so it works whatever the partition
# number is; the ESP carries /boot/grub/grub.cfg (written by tkinstall).
set -e
OUT=$1
GRUBLIB=${GRUBLIB:-/usr/lib/grub/i386-pc}
mkdir -p "$OUT"
cp "$GRUBLIB/boot.img" "$OUT/boot.img"
cat > "$OUT/embed.cfg" <<'CFG'
search --no-floppy --file --set=root /tkkernel.bin
set prefix=($root)/boot/grub
configfile $prefix/grub.cfg
CFG
MODS="biosdisk part_gpt part_msdos fat search search_fs_file multiboot2 normal configfile boot echo all_video vbe vga video_bochs video_cirrus"
grub-mkimage -O i386-pc -p /boot/grub -c "$OUT/embed.cfg" -o "$OUT/core.img" -d "$GRUBLIB" $MODS
