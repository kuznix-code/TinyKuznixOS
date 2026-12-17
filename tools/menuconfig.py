#!/usr/bin/env python3
"""make menuconfig - curses (or plain-text fallback) editor for .config.   --default writes defaults, --list prints options.
Options: bool [*]/[ ] (stored as =y / =n), string (stored as ="..."). Unset booleans mean "enabled"."""
import curses, os, sys
CFG = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '.config')
# (name, kind, default, title, help)
OPTS = [
 ('MODE_DESKTOP', 'bool', False, 'Desktop mode (framebuffer GUI, mouse cursor, tkwall)', 'Off = server build with no desktop code at all.'),
 ('FIRMWARE', 'bool', True, 'Firmware loader (/lib/firmware, linux-firmware blobs)', 'Lets drivers load binary firmware from the root filesystem (see docs/FIRMWARE.md).'),
 ('FIRMWARE_FILES', 'str', '', 'Firmware files to bundle into the image', 'Space separated paths below FWDIR (default /lib/firmware), e.g. "rtlwifi/rtl8821cufw.bin".'),
 ('DRV_I2C_HID', 'bool', True, 'I2C-HID touchpads (ELAN etc., AMD/Intel DesignWare)', 'Polled driver for laptop touchpads. `i2c_hid=0` in /etc/tk.conf disables at runtime.'),
 ('DRV_USB', 'bool', True, 'USB (xHCI) keyboard/mouse', 'Disables the xHCI driver; PS/2 only.'),
 ('DRV_USB_NET', 'bool', True, 'USB tethering / USB Ethernet (CDC-ECM, RNDIS)', 'Phone USB tethering and USB NICs show up as usb0. Needs DRV_USB.'),
 ('DRV_BLK', 'bool', True, 'Disk drivers (virtio-blk, AHCI, NVMe)', 'Needed by tkinstall.'),
 ('DRV_E1000', 'bool', True, 'Intel e1000 network driver', ''),
 ('DRV_RTL8169', 'bool', True, 'Realtek RTL8169/8168/8111 network driver', ''),
 ('DRV_VIRTIO_NET', 'bool', True, 'virtio-net network driver', ''),
 ('DESK_WALLPAPER', 'bool', True, 'Desktop: wallpaper changer + bundled wallpapers', 'Adds tkwall and ~1.4 MB of wallpapers (desktop mode).'),
 ('DESK_BFDI_THEME', 'bool', True, 'Desktop: selectable BFDI theme', 'Never the default; `tkwall theme bfdi` switches to it.'),
 ('DESK_WIN11_THEME', 'bool', True, 'Desktop: Windows 11 theme (default) + win11-bloom wallpaper', 'Taskbar, start menu, rounded window. Off = classic dark theme only.'),
 ('DESK_APPMENU', 'bool', True, 'Desktop: applications menu (.desktop files)', 'tkapps lists /usr/share/applications, ~/.local/share/applications, flatpak/snap exports and native tools in the start menu.'),
 ('SOUND', 'bool', True, 'Sound: Intel HDA driver + tkplay (~0.97 MB of wav files)', 'Needed for the startup/shutdown sounds. Off = no driver, no wav files.'),
 ('SOUND_STARTUP', 'bool', True, 'Sound: play the startup sound', '`sound=0` in /etc/tkinit.conf mutes at runtime. Needs SOUND.'),
 ('SOUND_SHUTDOWN', 'bool', True, 'Sound: play the shutdown sound', 'Power-off waits for it to finish. Needs SOUND.'),
 ('LINUX_GUI', 'bool', True, 'Alpine editions: run Linux GUI programs (tkx + X server on the framebuffer)', 'Only has an effect when built with ROOTFS (Alpine). Adds /dev/fb0 and /dev/input/event* support.'),
 ('PACKS', 'str', '', 'Optional Alpine packages for the installer', 'Space separated, e.g. "nano fastfetch" (needs network at build time).'),
 ('ALPINE_VERSION', 'str', '3.25', 'Alpine release for packages/rootfs', ''),
]
def load():
    v = {n: d for n, k, d, *_ in OPTS}
    if os.path.exists(CFG):
        for l in open(CFG):
            l = l.strip()
            if l.startswith('CONFIG_') and '=' in l:
                n, x = l[7:].split('=', 1)
                if n in v: v[n] = (x == 'y') if isinstance(v[n], bool) else x.strip('"')
    return v
def save(v):
    with open(CFG, 'w') as f:
        f.write('# TinyKuznixOS build configuration (make menuconfig)\n')
        for n, k, d, *_ in OPTS:
            f.write('CONFIG_%s=%s\n' % (n, ('y' if v[n] else 'n') if k == 'bool' else '"%s"' % v[n]))
def ui(sc, v):
    curses.curs_set(0); i = 0
    while True:
        sc.erase(); sc.addstr(0, 0, 'TinyKuznixOS configuration   [up/down] move  [space] toggle  [enter] edit text  [s] save+exit  [q] quit', curses.A_BOLD)
        for r, (n, k, d, t, h) in enumerate(OPTS):
            val = ('[*]' if v[n] else '[ ]') if k == 'bool' else '(%s)' % v[n]
            sc.addstr(2 + r, 2, '%s %s' % (val, t), curses.A_REVERSE if r == i else 0)
        sc.addstr(3 + len(OPTS), 2, OPTS[i][4][:curses.COLS - 4])
        c = sc.getch()
        if c in (curses.KEY_UP, ord('k')): i = (i - 1) % len(OPTS)
        elif c in (curses.KEY_DOWN, ord('j')): i = (i + 1) % len(OPTS)
        elif c == ord(' ') and OPTS[i][1] == 'bool': v[OPTS[i][0]] = not v[OPTS[i][0]]
        elif c in (10, 13) and OPTS[i][1] == 'str':
            curses.echo(); curses.curs_set(1); sc.addstr(5 + len(OPTS), 2, 'value: '); v[OPTS[i][0]] = sc.getstr().decode().strip(); curses.noecho(); curses.curs_set(0)
        elif c == ord('s'): return True
        elif c == ord('q'): return False
def plain(v):
    while True:
        for r, (n, k, d, t, h) in enumerate(OPTS): print('%2d) %s %s' % (r + 1, ('[*]' if v[n] else '[ ]') if k == 'bool' else '(%s)' % v[n], t))
        a = input('number to toggle/edit, s=save, q=quit: ').strip()
        if a == 's': return True
        if a == 'q': return False
        if a.isdigit() and 1 <= int(a) <= len(OPTS):
            n, k = OPTS[int(a) - 1][:2]
            v[n] = (not v[n]) if k == 'bool' else input('value: ').strip()
if __name__ == '__main__':
    v = load()
    if '--list' in sys.argv:
        for n, k, d, t, h in OPTS: print('CONFIG_%s  %s' % (n, t))
        sys.exit(0)
    if '--default' in sys.argv: v = {n: d for n, k, d, *_ in OPTS}; save(v); print('wrote .config'); sys.exit(0)
    ok = curses.wrapper(lambda sc: ui(sc, v)) if sys.stdin.isatty() and sys.stdout.isatty() else plain(v)
    if ok: save(v); print('saved .config')
