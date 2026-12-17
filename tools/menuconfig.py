#!/usr/bin/env python3
"""make menuconfig - Kconfig/busybox-style configuration editor for .config (curses, or a plain-text fallback).

  Up/Down move   Enter/Right open a submenu or edit a value   Space/y/n toggle   Left/Esc go back   ? help   / search
  s save   q quit

  --default   write the defaults        --list   print every option        --check   validate .config
Options: bool [*]/[ ] (stored =y / =n), string (stored ="..."). Options that are not set count as enabled (the Makefile treats only =n as off).
"""
import curses, os, sys

CFG = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '.config')

# The menu tree. Entries: ('menu', title, [children]) | ('bool'|'str', name, default, title, help, depends_on_or_None)
def B(name, default, title, help='', dep=None): return ('bool', name, default, title, help, dep)
def S(name, default, title, help='', dep=None): return ('str', name, default, title, help, dep)
def M(title, *kids): return ('menu', title, list(kids))

TREE = [
 M('General setup',
   B('MODE_DESKTOP', False, 'Desktop mode (framebuffer GUI)', 'Off = server build: full-screen console, no window/mouse/GUI code in the kernel or image at all.'),
   S('ALPINE_VERSION', '3.25', 'Alpine release for apk (/etc/apk/repositories)', 'main + community of this Alpine series are written to the rootfs, e.g. 3.25.'),
   S('PACKS', '', 'Optional Alpine packages offered by the installer', 'Space separated, e.g. "nano fastfetch"; downloaded at build time.'),
   B('FIRMWARE', True, 'Firmware loader (/lib/firmware)', 'Lets drivers load binary firmware from the root filesystem (docs/FIRMWARE.md).'),
   S('FIRMWARE_FILES', '', 'Firmware files to bundle', 'Space separated paths below FWDIR (default /lib/firmware), e.g. "rtlwifi/rtl8821cufw.bin".', 'FIRMWARE')),
 M('Device drivers',
   M('Input devices',
     B('DRV_USB', True, 'USB (xHCI) keyboard and mouse', 'Off = PS/2 only.'),
     B('DRV_I2C_HID', True, 'I2C-HID touchpads (ELAN, Synaptics ... on AMD/Intel DesignWare I2C)',
       'Polled driver for laptop touchpads. Disabled at runtime with `i2c_hid=0` in /etc/tk.conf.')),
   M('Network drivers',
     B('DRV_E1000', True, 'Intel e1000 / e1000e', ''),
     B('DRV_RTL8169', True, 'Realtek RTL8169 / 8168 / 8111 gigabit', 'PCI 10ec:8169, 8168, 8167, 8136, 8161.'),
     B('DRV_VIRTIO_NET', True, 'virtio-net', 'For QEMU/KVM guests.'),
     B('DRV_USB_NET', True, 'USB tethering / USB Ethernet (CDC-ECM, RNDIS)', 'Phone tethering and USB NICs show up as usb0.', 'DRV_USB')),
   M('Storage',
     B('DRV_BLK', True, 'Disk drivers (virtio-blk, AHCI, NVMe)', 'Required by tkinstall.')),
   M('Sound',
     B('SOUND', True, 'HD-Audio driver (Intel, AMD, any PCI class 04:03) + tkplay', 'Adds ~0.97 MB of wav files. Off = no driver, no sounds.'),
     B('SOUND_STARTUP', True, 'Play the startup sound', '`sound=0` in /etc/tkinit.conf mutes it at runtime.', 'SOUND'),
     B('SOUND_SHUTDOWN', True, 'Play the shutdown sound', 'Power-off waits for it to finish.', 'SOUND'))),
 M('Desktop',
   B('DESK_WALLPAPER', True, 'Wallpaper changer + bundled wallpapers', 'Adds tkwall and the wallpapers (~1.4 MB).', 'MODE_DESKTOP'),
   B('DESK_APPMENU', True, 'Applications menu (.desktop files)', 'tkapps lists /usr/share/applications, flatpak/snap exports and native tools.', 'MODE_DESKTOP'),
   M('Themes',
     B('DESK_WIN11_THEME', True, 'Windows 11 theme (default)', 'Taskbar, start menu, rounded windows. Off = classic dark theme only.', 'MODE_DESKTOP'),
     B('DESK_BFDI_THEME', True, 'BFDI theme', 'Never the default; `tkwall theme bfdi` switches to it.', 'MODE_DESKTOP')),
   B('LINUX_GUI', True, 'Run Linux GUI programs (tkx + X server on the framebuffer)', 'Adds /dev/fb0 and /dev/input/event* support.', 'MODE_DESKTOP')),
]

def flat(tree=None):
    for e in (TREE if tree is None else tree):
        if e[0] == 'menu':
            yield from flat(e[2])
        else:
            yield e
OPTS = {e[1]: e for e in flat()}

def load():
    v = {n: e[2] for n, e in OPTS.items()}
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
        for n, e in OPTS.items():
            f.write('CONFIG_%s=%s\n' % (n, ('y' if v[n] else 'n') if e[0] == 'bool' else '"%s"' % v[n]))

def visible(e, v):
    return e[0] == 'menu' or e[5] is None or bool(v.get(e[5]))

def label(e, v):
    if e[0] == 'menu': return '%s  --->' % e[1]
    if e[0] == 'bool': return '[%s] %s' % ('*' if v[e[1]] else ' ', e[3])
    return '(%s) %s' % (v[e[1]] or '', e[3])

def rows(menu, v):
    return [e for e in menu if visible(e, v)]

def search(v, q):
    q = q.lower()
    return [e for e in flat() if q in e[1].lower() or q in e[3].lower()]

def ui(sc, v):
    curses.curs_set(0)
    cp = curses.has_colors()
    if cp:
        curses.start_color(); curses.use_default_colors()
        curses.init_pair(1, curses.COLOR_WHITE, curses.COLOR_BLUE)    # background
        curses.init_pair(2, curses.COLOR_BLACK, curses.COLOR_WHITE)   # dialog box
        curses.init_pair(3, curses.COLOR_WHITE, curses.COLOR_BLUE)    # selection
        curses.init_pair(4, curses.COLOR_YELLOW, curses.COLOR_BLUE)   # title
    bg = curses.color_pair(1) if cp else 0
    box = curses.color_pair(2) if cp else 0
    sel = (curses.color_pair(3) | curses.A_BOLD) if cp else curses.A_REVERSE
    stack = [(TREE, 'TinyKuznixOS configuration', 0, 0)]
    cur, title, pos, top = stack.pop()
    dirty = False

    def dialog(lines, wait=True):
        h, w = sc.getmaxyx()
        ww = min(w - 4, max(len(l) for l in lines) + 4); hh = len(lines) + 2
        y, x = (h - hh) // 2, (w - ww) // 2
        for r in range(hh): sc.addstr(y + r, x, ' ' * ww, box)
        for r, l in enumerate(lines): sc.addstr(y + 1 + r, x + 2, l[:ww - 4], box)
        sc.refresh()
        return sc.getch() if wait else None

    def ask(prompt, initial=''):
        h, w = sc.getmaxyx()
        ww = min(w - 4, 64); y, x = h // 2 - 1, (w - ww) // 2
        for r in range(3): sc.addstr(y + r, x, ' ' * ww, box)
        sc.addstr(y, x + 2, prompt[:ww - 4], box)
        buf = initial
        curses.curs_set(1)
        while True:
            sc.addstr(y + 1, x + 2, (buf + ' ' * ww)[:ww - 4], box | curses.A_REVERSE)
            sc.move(y + 1, x + 2 + min(len(buf), ww - 5)); c = sc.getch()
            if c in (10, 13): break
            if c == 27: buf = None; break
            if c in (curses.KEY_BACKSPACE, 127, 8): buf = buf[:-1]
            elif 32 <= c < 127: buf += chr(c)
        curses.curs_set(0)
        return buf

    while True:
        h, w = sc.getmaxyx()
        sc.bkgd(' ', bg); sc.erase()
        sc.addstr(0, 2, title, curses.color_pair(4) | curses.A_BOLD if cp else curses.A_BOLD)
        sc.addstr(1, 2, 'Arrow keys navigate. <Enter> opens/edits, <Space> toggles, <Esc>/<Left> back, <?> help, </> search, <s> save, <q> quit', bg)
        items = rows(cur, v)
        pos = max(0, min(pos, len(items) - 1)) if items else 0
        vis = h - 6
        if pos < top: top = pos
        if pos >= top + vis: top = pos - vis + 1
        for r in range(vis):
            i = top + r
            if i >= len(items): break
            sc.addstr(3 + r, 3, (' ' + label(items[i], v) + ' ' * w)[:w - 6], sel if i == pos else bg)
        sc.addstr(h - 2, 2, ('%s' % (items[pos][4] if items and items[pos][0] != 'menu' else ''))[:w - 4], bg)
        c = sc.getch()
        if c in (curses.KEY_UP, ord('k')) and items: pos = (pos - 1) % len(items)
        elif c in (curses.KEY_DOWN, ord('j')) and items: pos = (pos + 1) % len(items)
        elif c == curses.KEY_NPAGE: pos = min(len(items) - 1, pos + vis)
        elif c == curses.KEY_PPAGE: pos = max(0, pos - vis)
        elif c in (curses.KEY_LEFT, 27, 127, curses.KEY_BACKSPACE):
            if stack: cur, title, pos, top = stack.pop()
            elif c == 27:
                pass
        elif c in (10, 13, curses.KEY_RIGHT) and items:
            e = items[pos]
            if e[0] == 'menu':
                stack.append((cur, title, pos, top)); cur, title, pos, top = e[2], e[1], 0, 0
            elif e[0] == 'str':
                r = ask(e[3], v[e[1]])
                if r is not None: v[e[1]] = r.strip(); dirty = True
            else:
                v[e[1]] = not v[e[1]]; dirty = True
        elif c in (ord(' '), ord('y'), ord('n')) and items and items[pos][0] == 'bool':
            n = items[pos][1]; v[n] = (not v[n]) if c == ord(' ') else (c == ord('y')); dirty = True
        elif c == ord('?') and items:
            e = items[pos]
            if e[0] == 'menu': dialog([e[1], '', 'A submenu: press <Enter> to open it.', '', 'press a key'])
            else: dialog(['CONFIG_%s' % e[1], e[3], '', e[4] or '(no further help)', 'Depends on: %s' % (e[5] or '-'), 'Default: %s' % (e[2] if e[0] == 'str' else ('y' if e[2] else 'n')), '', 'press a key'])
        elif c == ord('/'):
            q = ask('Search for (name or text):')
            if q:
                res = search(v, q)
                dialog(['Results for "%s":' % q, ''] + (['  CONFIG_%s  %s' % (e[1], e[3]) for e in res[:15]] or ['  (nothing found)']) + ['', 'press a key'])
        elif c == ord('s'):
            return True
        elif c == ord('q'):
            if not dirty or dialog(['Quit without saving?', '', '<y> yes   <any other key> no']) in (ord('y'), ord('Y')): return False

def plain(v):
    path = []
    cur = TREE
    while True:
        items = rows(cur, v)
        print('\n== %s ==' % ('/'.join(path) or 'TinyKuznixOS configuration'))
        for r, e in enumerate(items): print('%2d) %s' % (r + 1, label(e, v)))
        a = input('number, b=back, s=save, q=quit: ').strip()
        if a == 's': return True
        if a == 'q': return False
        if a == 'b':
            if path:
                path.pop(); cur = TREE
                for p in path: cur = next(e[2] for e in cur if e[0] == 'menu' and e[1] == p)
            continue
        if a.isdigit() and 1 <= int(a) <= len(items):
            e = items[int(a) - 1]
            if e[0] == 'menu': path.append(e[1]); cur = e[2]
            elif e[0] == 'bool': v[e[1]] = not v[e[1]]
            else: v[e[1]] = input('value: ').strip()

def check(v):
    bad = 0
    for n, e in OPTS.items():
        if e[0] == 'bool' and v[n] and e[5] and e[5] != 'MODE_DESKTOP' and not v[e[5]]:  # desktop options are simply inert in server builds
            print('CONFIG_%s is enabled but needs CONFIG_%s' % (n, e[5])); bad = 1
    return bad

if __name__ == '__main__':
    v = load()
    if '--list' in sys.argv:
        for n, e in OPTS.items(): print('CONFIG_%s  %s' % (n, e[3]))
        sys.exit(0)
    if '--check' in sys.argv: sys.exit(check(v))
    if '--default' in sys.argv: save({n: e[2] for n, e in OPTS.items()}); print('wrote .config'); sys.exit(0)
    ok = curses.wrapper(lambda sc: ui(sc, v)) if sys.stdin.isatty() and sys.stdout.isatty() else plain(v)
    if ok: save(v); print('saved .config')
