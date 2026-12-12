# TinyKuznixOS 0.1.1

A very small, **non-Linux** x86_64 kernel (**UEFI and legacy BIOS**) written in C that implements the **Linux syscall ABI**, so unmodified
Linux/musl programs run on it (static, PIE and dynamically linked via `ld-musl`). Boots from a USB stick or ISO,
starts a systemd/OpenRC-style init with boot progress, and gives you a shell. Early prototype: **amd64 only**.

## Build variants (4 ISOs)

| | built-in rootfs | Alpine rootfs |
|---|---|---|
| **no-desktop (server, default)** | `make` | `scripts/fetch-rootfs.sh && make ROOTFS=build/rootfs-amd64` |
| **desktop** | `make MODE=desktop` | `scripts/fetch-rootfs.sh && make MODE=desktop ROOTFS=build/rootfs-amd64` |

GitHub Actions (`.github/workflows/build.yml`) builds all four and uploads the ISOs as artifacts. Boot-test locally with `tools/qemu-test.py` (`--nic e1000|virtio-net-pci|none`, `--usb`, `--tablet`).
Needs: clang, lld, musl-tools (`musl-gcc`), python3 (+PIL), xorriso, mtools, dosfstools, grub-pc-bin + grub-common (BIOS boot). `make run` boots in QEMU+OVMF.
Write to USB: `dd if=build/amd64/tinykuznixos-server-builtin-amd64.iso of=/dev/sdX bs=4M` (works on UEFI *and* legacy BIOS machines: the ISO is a hybrid image).

### Boot paths

* **UEFI**: `EFI/BOOT/BOOTX64.EFI` on the ESP (`src/arch/x86_64/efi.c`).
* **Legacy BIOS (CSM)**: GRUB (i386-pc, El Torito for CD/DVD, hybrid MBR for USB sticks) loads `/boot/tkkernel.bin` as a multiboot2 kernel with `/boot/initrd.tar` as a module (`src/arch/x86_64/bios.c`: 32-bit stub -> long mode -> same `kmain`). The same kernel objects are used; `tools/pe2mb2.py` turns the fixed-base PE into the multiboot2 image. Kernel command line (edit in GRUB): `mode=desktop|server`, `strace=1`. Test with `tools/qemu-test.py --bios [--usbdisk]`.
* Memory: all RAM the firmware reports is used (no cap); `free`, `/proc/meminfo`, the boot log and the desktop bar show total vs. real free RAM. The root RAM disk is limited to 128 MiB on every system (`df` shows 128M).
* Terminal: `TERM=linux`; ~45 common terminfo entries are installed in `/usr/share/terminfo` and `clear` wipes the whole screen. In desktop mode the machine first shows the same text boot log as server mode and the desktop opens after the multi-user target.

* **no-desktop mode** (`mode=server`, default): full-screen text console, no windows - boot logs and the shell.
* **desktop mode** (`mode=desktop`): framebuffer desktop with a terminal window and mouse cursor.
* **built-in rootfs**: static musl programs: `tkinit` (init), `tksh` (shell), `tkbox` (ls cat cp mv rm mkdir ps free mount ...),
  `tkfetch`, `tktest` (kernel self-test), `hello`, `gfxdemo`.
* **Alpine rootfs**: Alpine minirootfs (dynamic musl + busybox) with TinyKuznixOS' `tkinit` as PID 1 (`/sbin/tkinit`, Alpine's own
  `/sbin/init` and busybox are left untouched) and busybox `ash` as the console shell.
  The Alpine variants are built and smoke-tested in CI only; they have not been run on real hardware.

## What's inside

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
* **Kernel identity**: `uname` reports `TinyKuznixOS 0.1.1` (not Linux). Programs that insist on `uname -s == Linux` need a shim.

Boot config `/etc/tk.conf`: `mode=server|desktop`, `init=/sbin/tkinit`, `strace=1`.
Layout: `src/arch/x86_64`, `src/core` (mm, scheduler, syscalls), `src/fs` (vfs, tar, elf, proc), `src/drivers` (tty, input, pci, usb),
`src/gui`, `userland/`, `rootfs-overlay/`, `scripts/`, `tools/` (`qemu-test.py` headless boot tests: `--usb`, `--tablet`, `--type CMD`).

Inside the OS run `tktest` for a 50-check kernel compatibility self-test and `tkfetch` for system info.
See docs/ROADMAP.md. License: MIT (font data derived from DejaVu Sans Mono, Bitstream Vera license).
