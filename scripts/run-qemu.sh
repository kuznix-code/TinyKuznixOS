#!/bin/sh
# run-qemu.sh image.iso [extra qemu args]   - boots with OVMF; add -display none -serial stdio for headless
ISO=$1; shift
CODE=${OVMF_CODE:-/usr/share/OVMF/OVMF_CODE_4M.fd}
VARS=$(mktemp); cp ${OVMF_VARS:-/usr/share/OVMF/OVMF_VARS_4M.fd} "$VARS"
exec qemu-system-x86_64 -machine q35 -m ${RAM:-128} \
  -drive if=pflash,format=raw,readonly=on,file="$CODE" -drive if=pflash,format=raw,file="$VARS" \
  -cdrom "$ISO" -boot d "$@"
