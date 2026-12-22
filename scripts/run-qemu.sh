#!/bin/sh
# run-qemu.sh image.iso [extra qemu args]   - boots with OVMF; add -display none -serial stdio for headless
ISO=$1; shift
CODE=${OVMF_CODE:-/usr/share/OVMF/OVMF_CODE_4M.fd}
VARS=$(mktemp); cp ${OVMF_VARS:-/usr/share/OVMF/OVMF_VARS_4M.fd} "$VARS"
# sound: AUDIO=pa|pipewire|alsa|sdl|coreaudio|dsound|none (default: the first one this QEMU offers; none = no sound card)
if [ -z "${AUDIO:-}" ]; then
  for b in pipewire pa alsa sdl coreaudio dsound; do
    qemu-system-x86_64 -audiodev help 2>/dev/null | grep -qx "$b" && { AUDIO=$b; break; }
  done
fi
[ "${AUDIO:-none}" = none ] || set -- -audiodev "$AUDIO,id=snd0" -device ich9-intel-hda -device hda-output,audiodev=snd0 "$@"
exec qemu-system-x86_64 -machine q35 -m ${RAM:-128} \
  -drive if=pflash,format=raw,readonly=on,file="$CODE" -drive if=pflash,format=raw,file="$VARS" \
  -cdrom "$ISO" -boot d "$@"
