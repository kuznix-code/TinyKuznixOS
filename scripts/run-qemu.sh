#!/bin/sh
# run-qemu.sh image.iso [extra qemu args]   - boots with OVMF; add -display none -serial stdio for headless
ISO=$1; shift
CODE=${OVMF_CODE:-/usr/share/OVMF/OVMF_CODE_4M.fd}
VARS=$(mktemp); cp ${OVMF_VARS:-/usr/share/OVMF/OVMF_VARS_4M.fd} "$VARS"
# sound: AUDIO=pa|pipewire|alsa|sdl|none. Default: the first backend whose server is really running (a backend QEMU merely
# supports is not enough: e.g. WSL has PulseAudio via WSLg but no PipeWire daemon); no sound card when none is found.
if [ -z "${AUDIO:-}" ]; then
  RD=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}
  HELP=$(qemu-system-x86_64 -audiodev help 2>/dev/null)
  has() { echo "$HELP" | grep -qx "$1"; }
  if has pipewire && [ -S "$RD/pipewire-0" ]; then AUDIO=pipewire
  elif has pa && { [ -S "$RD/pulse/native" ] || [ -S /mnt/wslg/PulseServer ] || [ -n "${PULSE_SERVER:-}" ]; }; then
    AUDIO=pa; [ -S /mnt/wslg/PulseServer ] && [ -z "${PULSE_SERVER:-}" ] && export PULSE_SERVER=unix:/mnt/wslg/PulseServer
  elif has alsa && [ -e /dev/snd/controlC0 ]; then AUDIO=alsa
  else AUDIO=none; fi
fi
[ "$AUDIO" = none ] || set -- -audiodev "$AUDIO,id=snd0" -device ich9-intel-hda -device hda-output,audiodev=snd0 "$@"
exec qemu-system-x86_64 -machine q35 -m ${RAM:-128} \
  -drive if=pflash,format=raw,readonly=on,file="$CODE" -drive if=pflash,format=raw,file="$VARS" \
  -cdrom "$ISO" -boot d "$@"
