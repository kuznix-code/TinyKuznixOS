# TinyKuznixOS 0.2.0.beta5

A very small, **non-Linux** x86_64 kernel (**UEFI and legacy BIOS**) written in C that implements the **Linux syscall ABI**, so unmodified
Linux/musl programs run on it (static, PIE and dynamically linked via `ld-musl`). Boots from a USB stick or ISO,
starts a systemd/OpenRC-style init with boot progress, and gives you a shell. Early prototype: **amd64 only**.

## Screenshots

| Windows XP theme | TinyKuznixOS 0.1.x theme |
|---|---|
| ![XP](docs/images/theme-winxp.png) | ![0.1.x](docs/images/theme-tkos01.png) |

Device profiles (`make PROFILE=tv|phone|pda|tablet|oldphone`, amd64): a desktop-mode ISO that boots into a full-screen launcher (`tklauncher`; mouse/touch, arrows + Enter, digits).

| TV | Phone | Tablet |
|---|---|---|
| ![TV](docs/images/profile-tv.png) | ![Phone](docs/images/profile-phone.png) | ![Tablet](docs/images/profile-tablet.png) |

| PDA | Old phone (feature phone, T9-style menu) |
|---|---|
| ![PDA](docs/images/profile-pda.png) | ![Old phone](docs/images/profile-oldphone.png) |

The launcher tiles are real (Terminal, Settings, Network, Install, Restart, Power off); the profiles change layout, scale and look only - there are no phone/TV drivers (modem, remote control, ...) yet.

## Build

```
make build-deps     # static musl, busybox 1.38.0, apk-tools v3.0.8, nano, fastfetch  -> build/deps/<arch>/rootfs
make                # = make build-deps && make iso       (server, the default)
make MODE=desktop   # framebuffer desktop
```

Two ISOs (`server`, `desktop`), both with the same static userland; `tksh` is the default `sh`, busybox ash runs scripts, and
`apk` uses Alpine 3.25 `main` + `community` (`/etc/apk/repositories`). `NO_DEPS=1 make` skips `build-deps` (uses the existing
`build/deps`); `LIVE=0` / `LOG_TAIL=N|all` control how `build-deps` shows its logs; `BUSYBOX_URL=/path/file.tar.bz2` (and `*_URL`,
`*_TARBALL`) use local tarballs. GitHub Actions (`.github/workflows/build.yml`) builds build-deps once and both ISOs.
Boot-test locally with `tools/qemu-test.py` (`--nic e1000|virtio-net-pci|none`, `--usb`, `--tablet`).
Needs: clang, lld, gcc, make, python3 (+PIL), xorriso, mtools, dosfstools, grub-pc-bin + grub-common (BIOS boot), curl, git, perl, bzip2, xz,
meson, ninja, pkg-config, cmake, imagemagick. `make run` boots in QEMU+OVMF.
Write to USB: `dd if=build/amd64/tinykuznixos-amd64.iso of=/dev/sdX bs=4M` (works on UEFI *and* legacy BIOS machines: the ISO is a hybrid image).

### Boot paths

* **UEFI**: `EFI/BOOT/BOOTX64.EFI` on the ESP (`src/arch/x86_64/efi.c`).
* **Legacy BIOS (CSM)**: GRUB (i386-pc, El Torito for CD/DVD, hybrid MBR for USB sticks) loads `/boot/tkkernel.bin` as a multiboot2 kernel with `/boot/initrd.tar` as a module (`src/arch/x86_64/bios.c`: 32-bit stub -> long mode -> same `kmain`). The same kernel objects are used; `tools/pe2mb2.py` turns the fixed-base PE into the multiboot2 image. Kernel command line (edit in GRUB): `mode=desktop|server`, `strace=1`. Test with `tools/qemu-test.py --bios [--usbdisk]`.
* Memory: all RAM the firmware reports is used (no cap); `free`, `/proc/meminfo`, the boot log and the desktop bar show total vs. real free RAM. The live system's root RAM disk is 128 MiB; an installed system shows the whole partition size (`/etc/tk.rootsize`).
* Terminal: `TERM=linux`; ~45 common terminfo entries are installed in `/usr/share/terminfo` and `clear` wipes the whole screen. In desktop mode the machine first shows the same text boot log as server mode and the desktop opens after the multi-user target.

* **no-desktop mode** (`mode=server`, default): full-screen text console, no windows - boot logs and the shell. Server builds are compiled
  with `TK_DESKTOP=0`: the window/bar/mouse-cursor code, pointer input handling and `gfxdemo` are not in the kernel or the image at all
  (the server ISO is about 4 MB, including the installer).
* **desktop mode** (`mode=desktop`): framebuffer desktop with a terminal window, mouse cursor, taskbar clock (CMOS RTC; `tz=+60` in `/etc/tk.conf` shifts it, minutes) and
  themes: `tkwall theme win11|win11dark|win10|win7|winxp|bfdi|classic|tkos01` (also switches to the theme's wallpaper; `tkwall theme NAME keep` keeps the current one,
  `tkwall set NAME` / `tkwall next` change wallpapers). Windows 10/7/XP move the start button to the left; `tkos01` is the 0.1.x look (bar on top, version left, uptime + RAM right).
* **built-in rootfs**: static musl programs: `tkinit` (init), `tksh` (shell), `tkbox` (ls cat cp mv rm mkdir ps free mount ...),
  `tkfetch`, `tktest` (kernel self-test), `hello`, `gfxdemo`.
* **Alpine rootfs**: Alpine minirootfs (dynamic musl + busybox) with TinyKuznixOS' `tkinit` as PID 1 (`/sbin/tkinit`, Alpine's own
  `/sbin/init` and busybox are left untouched) and busybox `ash` as the console shell.
  The Alpine variants are built and smoke-tested in CI only; they have not been run on real hardware.

## Installing to a disk, and updating

Boot the ISO and run **`tkinstall`**. It lists the disks it can write to (virtio-blk, AHCI/SATA and NVMe), asks you to confirm by typing the
disk name, and then creates a GPT with a 1 MiB BIOS-boot partition and a FAT32 EFI system partition (`TinyKuznixOS ESP`) holding the kernel
(`EFI/BOOT/BOOTX64.EFI` for UEFI; `tkkernel.bin` + GRUB for legacy BIOS) and `initrd.tar`. The installed disk boots on both UEFI and BIOS machines.
The root file system is still the RAM-backed initrd, exactly like the live image; installing makes that image persistent and updatable.

```
tkinstall                                  interactive
tkinstall --disk vda --packs nano,fastfetch --yes
tkinstall --payload FILE                   install from a downloaded update bundle instead of the running image
```

**Optional Alpine packages.** Images built with `make PACKS="nano fastfetch"` (CI does this for the two Alpine-rootfs ISOs) carry those
packages (and whatever dependencies the base rootfs lacks, resolved from Alpine's APKINDEX and checksum-verified by `tools/mkpacks.py`) and the
installer offers them. They are unpacked in the live image too, so `nano` and `fastfetch` work straight from the ISO; the installer keeps only the
chosen ones in the installed initrd. `nano` and `fastfetch` are the packages verified to work;
others are not offered because they are not known to work yet.

**`tkupdate`** replaces kernel + initrd on an installed disk and re-applies the packages that were chosen at install time:

```
tkupdate --check --url http://HOST/DIR     is a newer version available?
tkupdate --url http://HOST/DIR             download, verify (sha256), install
tkupdate --file tinykuznixos-...update.tar install a bundle you copied over yourself
```

`make update` (CI: every variant) produces `tinykuznixos-<variant>-amd64.update.tar` and `<variant>.latest` (version, bundle name, sha256).
Put both on any plain-HTTP server and point `tkupdate` at it (or set `url=http://...` in `/etc/tkupdate.conf`).
**HTTPS is not supported yet** (the in-kernel stack has no TLS), so GitHub release URLs cannot be used directly.
Limitations: the installer targets whole disks (no dual boot / partitioning choices), USB mass-storage and IDE/ATA disks are not supported yet,
and the installed system's root is RAM-only: files you create are lost at reboot (only kernel/initrd/package updates persist).

## What's inside

* **Disks**: polled drivers for virtio-blk (legacy/transitional), AHCI (SATA) and NVMe; `/dev/vda`, `/dev/sda`, `/dev/nvme0n1`, read-only
  `/dev/initrd`, `/proc/partitions`, `BLKGETSIZE64`-style ioctls, `fsync` flushes the drive cache.
* **Kernel**: per-process address spaces with demand paging, preemptive scheduler (250 Hz), fork/vfork/clone (threads), execve
  (ELF static/PIE/dynamic, `#!`), signals with `rt_sigframe`, pipes, sockets (AF_UNIX socketpair), epoll/poll/select, futex, eventfd,
  an in-memory VFS with `/dev` and `/proc`, a tty line discipline with termios. All Linux syscalls are covered or answered with a
  proper errno, see [docs/SYSCALLS.md](docs/SYSCALLS.md). A fault in a user program kills that program (SIGSEGV), never the kernel.
  Debug aid: `strace=1` in `/etc/tk.conf` traces every syscall to the serial port.
* **libc**: musl. Programs are built with `musl-gcc -static`; the Alpine rootfs brings its own `ld-musl`.
* **Init system**: `tkinit` mounts the pseudo filesystems, sets the hostname, runs unit files from `/etc/tkinit.d/*.unit`
  in three stages (`sysinit`, `basic`, `multi-user`) with `[  OK  ]` / `[FAILED]` progress lines and "Reached target" markers,
  then respawns a console shell. `tkinit reboot|poweroff` talk to PID 1. Config: `/etc/tkinit.conf`.
* **tkfetch**: fastfetch-like system summary (OS, kernel, uptime, init, shell, resolution, CPU, memory).
* **Input**: PS/2 keyboard, mouse and laptop touchpads (IntelliMouse wheel), plus a polled **xHCI USB** driver: HID keyboards,
  mice, tablets/touch screens (report-descriptor parser). Works on PCs with no PS/2 controller at all.
  Limitations: devices must be on a root port (no external hubs yet), I2C-HID touchpads and USB 1.x companion controllers
  (EHCI/UHCI/OHCI) are not supported, no keyboard layouts other than US.

* **Networking** (QEMU/VMs first): in-kernel TCP/IP stack (ARP, IPv4, ICMP, UDP, TCP with retransmission, loopback, DHCP client at boot)
  with BSD sockets (`AF_INET` stream/datagram/ICMP-ping) for unmodified musl programs, including DNS through musl's resolver.
  Drivers: **virtio-net** (legacy/transitional, QEMU default for `-nic user,model=virtio-net-pci`) and **Intel e1000/e1000e**
  (QEMU's default NIC, VirtualBox, VMware). `tkbox` ships `ifconfig ping nslookup wget nc`. QEMU: `qemu-system-x86_64 ... -nic user`.
  Limitations: IPv4 only, no IP fragmentation, no TLS in `wget`, no Wi-Fi, no real-hardware NIC drivers beyond e1000-class, modern-only (non-transitional) virtio.
* **Kernel identity**: `uname` reports `TinyKuznixOS 0.2.0.beta5` (not Linux). Programs that insist on `uname -s == Linux` need a shim.

Boot config `/etc/tk.conf`: `mode=server|desktop`, `init=/sbin/tkinit`, `strace=1`.
Build knobs: `MODE=server|desktop`, `ROOTFS=dir` (Alpine), `PACKS="nano fastfetch"` (optional packages for the installer), `make update`.
Layout: `src/arch/x86_64`, `src/core` (mm, scheduler, syscalls), `src/fs` (vfs, tar, elf, proc), `src/drivers` (tty, input, pci, usb),
`src/gui`, `userland/`, `rootfs-overlay/`, `scripts/`, `tools/` (`qemu-test.py` headless boot tests: `--usb`, `--tablet`, `--type CMD`).

Inside the OS run `tktest` for a 50-check kernel compatibility self-test and `tkfetch` for system info.
See docs/ROADMAP.md. License: MIT (font data derived from DejaVu Sans Mono, Bitstream Vera license).

## Build configuration

`make menuconfig` (curses; `make defconfig` for defaults) writes `.config`: desktop/server mode, drivers (I2C-HID touchpad, xHCI USB, disk, e1000, virtio-net), desktop wallpapers/BFDI theme, Alpine packages. Unset options stay enabled.

## 0.2.0.beta5 highlights

More cross toolchains (GCC, clang targets, Android), many GCC and LLVM versions, KDE 4/5, GNOME 2, MATE, Cinnamon, XFCE 3 and 4.4 recipes, distrobox, 15 generated wallpapers. All new recipes are experimental and unbuilt. See docs/RELEASE-0.2.0.beta5.md.

## 0.2.0.beta4 highlights

Foreign syscall ABIs (Windows, Darwin, Zircon, FreeBSD, OpenBSD, NetBSD; static binaries, see docs/ABI.md), 135 more package recipes including the GCC stack and GNOME shell (experimental). See docs/RELEASE-0.2.0.beta4.md.

## 0.2.0.beta3 highlights
* `tkinstall --update` / `tkupdate` supports **https** (OpenSSL, certificate and host name always verified, CA bundle in `/etc/ssl/certs`).
* Optional packages (none by default): `make menuconfig` -> Packages (30 recipes incl. GTK 3 chain, lua, curl, tmux...), custom recipes via `make pkg-new NAME=x`; see docs/PACKAGES.md.
* RTL8169 PHY autonegotiation; I2C-HID touchpad diagnostics and `i2c_hid_addr=` / `i2c_hid_base=` in `/etc/tk.conf`.
* Windows 11 style desktop (taskbar, start menu = application launcher for `.desktop` files, rounded window, win11-bloom wallpaper); `tkwall theme win11|win11dark|classic|bfdi`.
* Smooth window dragging and batched terminal drawing; wallpaper kept as RGB565 (<= 1280x720). RAM shown is what the OS really uses (~5 MB server, ~8-12 MB desktop in QEMU).
* Intel HDA sound: startup/shutdown sounds (`make menuconfig` -> SOUND*), `tkplay`.
* `tkinstall`: install alongside existing systems in free space (GPT/UEFI), partition editor, `--keep`/`--erase`/`--size-mb`.
* AF_UNIX named sockets, `sendmmsg`/`recvmmsg`, `/dev/fb0`, `/dev/input/event0`; Alpine editions get `tkx` for Linux GUI programs (see docs/LINUX-GUI.md).
* `.config` (menuconfig) now also triggers a kernel rebuild when it changes.

