# Firmware (linux-firmware) support

Drivers that need a binary blob call `fw_request(name, &data, &len)` / `fw_release(data)` (`src/core/firmware.c`).
The loader reads `name` from `/lib/firmware/updates/`, `/lib/firmware/`, then `/usr/lib/firmware/` of the root
filesystem (`..` and absolute names are rejected, max 16 MiB). Result: 0, `-ENOENT` (not found) or `-ENOSYS` (only a
`.zst`/`.xz` copy exists - decompression is not implemented, unpack it on the host).

Getting blobs onto the system (all optional):
- **Alpine userland:** `apk add linux-firmware-rtlwifi` (or any `linux-firmware-*` subpackage) from the running system.
- **Build time:** `make FW="rtlwifi/rtl8821cufw.bin" FWDIR=/path/to/linux-firmware` copies the files into `/lib/firmware`
  of the initrd (also settable via `make menuconfig`: "Firmware files to bundle").
- **Disable:** `make menuconfig` -> Firmware loader off (every `fw_request` then returns `-ENOENT`).

Status: the loader exists and is used by no driver yet (there is no Wi-Fi or other firmware-needing driver). Firmware
blobs have their own licences (see `WHENCE` in linux-firmware); the repository does not ship any.
