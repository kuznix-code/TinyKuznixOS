#!/bin/sh
# run-qemu-i686.sh tkkernel.elf - boot the i686 kernel under qemu-system-i386 (multiboot, serial on stdio)
exec qemu-system-i386 -kernel "${1:-build/i686/tkkernel.elf}" -display none -serial stdio -m 128 -no-reboot
