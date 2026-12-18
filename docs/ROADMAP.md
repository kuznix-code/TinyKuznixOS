# Roadmap

Done: UEFI boot, framebuffer console/desktop, full Linux syscall surface (docs/SYSCALLS.md), fork/exec/threads/signals, musl userland,
tkinit boot progress, tkfetch, PS/2 + xHCI USB input, 4 ISO variants in CI, TCP/IP networking (virtio-net, e1000).
0.1.2: disk drivers (virtio-blk, AHCI, NVMe), `tkinstall` (GPT + FAT32 ESP, UEFI + BIOS/GRUB, optional Alpine packages), `tkupdate`,
desktop code removed from server builds, smaller ISOs.
0.1.3: boot fix for real hardware - user SS had RPL 0 after SYSRET, so the first IRETQ to init raised #GP and init restarted in a loop.

0.2.0.beta1: desktop wallpaper changer (`tkwall list|set|next|none|theme`, kernel syscalls 1009/1010), default wallpaper kuznix-banner,
selectable BFDI desktop theme (not the default), wallpapers: kuznix-banner, windows7, bfdi-*; `reboot` fix (SIGTERM = reboot);
version compare understands `.betaN`.

0.2.0.beta1 (cont.): polled I2C-HID touchpad driver (UNTESTED on hardware) and `make menuconfig` (.config).

0.2.0.beta1 (cont.): optional firmware loader (`fw_request`, /lib/firmware, linux-firmware; docs/FIRMWARE.md) - no driver uses it yet.

0.2.0.beta1 (cont.): `df` shows ~0 MB used on a fresh live system (initrd-backed files are no longer charged to the ramdisk); initial arm64
(server only): UEFI entry, PL011 serial, generic timer, frame allocator, MMU takeover, EL1 vectors; boots in QEMU (CI). Kernel proper not ported.

0.2.0.beta1 (cont.): initial i686 (server only): multiboot boot path with serial/VGA, PIT tick, memory, paging, int 0x80; boots in QEMU (CI).

Planned for 0.2.0 (not started): RTL8811CU Wi-Fi (USB + 8821cu firmware/driver, WPA), more syscalls
for apk/GTK4, vim freeze + segfault investigation, smaller ISOs, live-ISO "~0 MB used" disk, and the arm64/i686 kernel ports beyond the boot paths.

Next:
- USB mass storage and IDE/ATA disks; a persistent root/data filesystem (ext4/FAT) - the root is RAM-only today.
- TLS (so `tkupdate` can use https:// release URLs), more Alpine packages beyond nano and fastfetch.
- Networking: IPv6, TLS, more NIC drivers (rtl8139/8169, USB ethernet, Wi-Fi), modern virtio, IP fragmentation, AF_UNIX named sockets.
- USB hubs, EHCI fallback, I2C-HID touchpads (needs ACPI), keyboard layouts.
- SMP, copy-on-write fork, swap-less memory pressure handling.
- Other architectures (arm64, riscv64): see PORTING.md.

## USB tethering (0.2.0.beta1, amd64)
CDC-ECM and RNDIS (Android "USB tethering", USB Ethernet dongles) via the xHCI driver; the adapter appears as `usb0`.
Used at boot when no PCI NIC exists, or hot-plugged: run `dhcp` afterwards. Tested under QEMU (RNDIS: DHCP + ping); CDC-ECM and real phones are untested.
Not supported: NCM, ipheth (iPhone), hubs, devices whose network function is not in the first configuration. Disable with `DRV_USB_NET=n` in `make menuconfig`.
0.2.0.beta3: Windows 11 desktop theme (taskbar, start menu listing .desktop applications via `tkapps`, rounded window, win11-bloom wallpaper); smooth window dragging (no framebuffer reads, only uncovered wallpaper is repainted) and batched terminal rendering; wallpaper kept as RGB565 (<= 1280x720); honest RAM accounting (used = allocated frames + heap + images); Intel HDA driver + `tkplay` + startup/shutdown sounds (menuconfig SOUND*); tkinstall partitioning/multi-boot; `.config` changes rebuild the kernel; Alpine editions: `tkx` (Linux GUI programs on /dev/fb0).


## 0.2.0.beta3 - status

Done: `make build-deps` (static musl, busybox 1.38.0, apk-tools v3.0.8, nano, fastfetch; Alpine 3.25 repositories), alpine-* variants removed,
tksh as `sh` (scripts run through busybox ash), apk/`#!` kernel-stack fix, full-partition `/` on installed systems, RTL8169 ethernet,
all-AMD HDA audio probing, hardened I2C-HID (Elan) probe, Kconfig-style `make menuconfig`.
Desktop: window manager (several app windows, focus, drag, minimise, close = SIGTERM), `tkgui.h` client library (syscalls 1030-1034),
Settings app (wallpaper previews, themes, sound, network, updates), GUI installer, open/close/minimise animations, taskbar clock + date,
themes Windows 11 (light/dark), 10, 7, XP, BFDI, classic and tkos 0.1.x with per-theme layouts, 12 wallpapers (1920x1080).

Not done / needs hardware: Elan touchpad `AMD0010:00` and RTL8169 are untested on real hardware; the kernel itself is still x86-64 only
(`ARCH=i686` and `ARCH=arm64` build only their initial boot stubs; a full port needs per-arch paging, interrupts, syscall entry and drivers);
`make build-deps` builds the amd64 userland only; Wi-Fi manager and USB tethering UI are not part of beta3.
