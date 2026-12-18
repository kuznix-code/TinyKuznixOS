# TinyKuznixOS 0.2.0.beta3

**Title:** TinyKuznixOS 0.2.0.beta3 - window manager, GUI settings & installer, static userland, device profiles

**Description:**

Third beta of the 0.2.0 series: a small, non-Linux x86-64 kernel (UEFI and BIOS) that implements the Linux syscall ABI and runs unmodified static musl programs. **amd64 only**; arm64 and i686 still build only their initial boot stubs.

## Highlights

- **Desktop:** a real window manager (several app windows, focus, drag, minimise, taskbar buttons, open/close animations; closing a window ends its program). Taskbar clock and date. Terminal reopens when its shell respawns.
- **Themes:** Windows 11 (light/dark), Windows 10, Windows 7, Windows XP, BFDI, classic and the 0.1.x look (bar on top). Each theme sets its own layout, start button and default wallpaper. All wallpapers are 1920x1080.
- **GUI apps:** *Settings* (wallpaper previews, themes, sound, network, updates, about) and a *GUI installer*.
- **Static userland (`make build-deps`):** musl, busybox 1.38.0, apk-tools 3.0.8, zlib, OpenSSL, ncurses, nano and fastfetch, all static; `make` runs it first. The alpine-* image variants are gone, and `/bin/sh` is tksh.
- **Updates over https:** `tkupdate` verifies certificates and host names (CA bundle in the image); http still works.
- **Optional packages (off by default):** `make menuconfig` -> Packages, 30 buildroot-style recipes including a GTK 3 chain (experimental), plus your own recipes (`make pkg-new NAME=x`). See `docs/PACKAGES.md`.
- **Device profiles (new ISOs):** `PROFILE=tv|phone|pda|tablet|oldphone` boots into a full-screen launcher. These change layout and look only; there are no modem or remote-control drivers.
- **Hardware:** RTL8169 ethernet (with PHY autonegotiation), AMD HDA audio probing, Elan I2C-HID touchpad with address-scan diagnostics (`i2c_hid_addr=`, `i2c_hid_base=` in `/etc/tk.conf`).
- **Fixes:** apk `#GP` crash (kernel stack overflow in the ELF loader); installed systems now use the full root partition instead of 128 MB.
- **menuconfig:** redesigned as a Kconfig/busybox-style tree with submenus, help, search.

## Known limitations

- Touchpad, RTL8169 and AMD audio are untested on real hardware.
- Optional-package recipes are untested (GTK 3 especially; static GTK is not officially supported).
- Real Alpine `apk add` and an installed-disk boot were not re-verified end to end.
- Wi-Fi manager and ports to other architectures are not done (see `docs/ROADMAP.md`).
