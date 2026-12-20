# Linux GUI programs, application menu, sound (0.2.0.beta4)

## Application menu (desktop mode)
`tkapps` (started by tkinit) reads the freedesktop `.desktop` files from `$XDG_DATA_HOME`, `~/.local/share`,
`~/.local/share/flatpak/exports/share`, every directory in `$XDG_DATA_DIRS` (default `/usr/local/share:/usr/share`),
`/var/lib/flatpak/exports/share` and `/var/lib/snapd/desktop` (the `applications/` subdirectory of each), skips `NoDisplay`/`Hidden`
entries and entries whose `TryExec` is missing, and fills the start menu (syscall 1012). It rescans about every 25 s, so programs
installed with `apk add` show up by themselves. Picking an entry: `Terminal=true` commands are typed into the desktop terminal,
other entries are started through `tkx` when it exists (Alpine editions), otherwise with `sh -c`.

## Linux GUI programs (Alpine editions only)
Kernel side (all builds): `/dev/fb0` (fbdev ioctls + `mmap`, uncached), `/dev/input/event0` (evdev: PS/2 keyboard, mouse, touchpad;
while it is open the keyboard goes to it and not to the terminal), VT ioctls, `KDSETMODE` (graphics mode pauses the desktop),
AF_UNIX named sockets (`/tmp/.X11-unix/X0`, abstract names), `sendmmsg`/`recvmmsg`.
Alpine editions add `/usr/bin/tkx` and `/etc/X11/xorg.conf.d/10-tinykuznix.conf`. One-time setup inside the running system:

    apk add xorg-server xf86-video-fbdev xf86-input-evdev xinit      # + a window manager / the apps you want
    tkx xterm            # or pick the program from the start menu

STATUS: the kernel interfaces are tested in QEMU (framebuffer mmap, evdev, AF_UNIX); running a real X server needs the Alpine
rootfs, which could not be downloaded where this was developed, so Xorg itself is UNTESTED. Known gaps: USB keyboards are not
delivered as key events yet (PS/2 and I2C keyboards/pointers are), no SCM_RIGHTS fd passing, no SysV shared memory (MIT-SHM is skipped).

## Sound
`CONFIG_SOUND`: Intel HDA driver (QEMU `-device intel-hda -device hda-output`, most laptops), `tkplay [-w] file.wav` (16-bit PCM,
44.1/48 kHz ...). tkinit plays `/usr/share/sounds/startup.wav` once the system is up and `shutdown.wav` before power-off (waits for
it). Disable in menuconfig (`SOUND`, `SOUND_STARTUP`, `SOUND_SHUTDOWN`) or at runtime with `sound=0` in `/etc/tkinit.conf`.
Real codecs differ: if a laptop stays silent, boot with `tkplay -w /usr/share/sounds/startup.wav` and report the "Sound:" boot line.
