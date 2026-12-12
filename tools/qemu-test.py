#!/usr/bin/env python3
"""Headless boot test: qemu-test.py ISO [--expect TEXT]... [--type CMD]... [--timeout S] [--usb] [--ram MB]

Boots the ISO under QEMU+OVMF with the serial console captured, optionally types commands into the guest through the
QEMU monitor (sendkey) and checks that every --expect string shows up in the serial output.
Exit status 0 = all expectations met, 1 = something missing, 2 = QEMU/OVMF problem.
"""
import argparse, os, shutil, socket, subprocess, sys, tempfile, time

KEYS = {' ': 'spc', '\n': 'ret', '-': 'minus', '=': 'equal', '.': 'dot', ',': 'comma', '/': 'slash', ';': 'semicolon',
        "'": 'apostrophe', '\\': 'backslash', '[': 'bracket_left', ']': 'bracket_right', '`': 'grave_accent', '\t': 'tab'}
SHIFTED = {'!': '1', '@': '2', '#': '3', '$': '4', '%': '5', '^': '6', '&': '7', '*': '8', '(': '9', ')': '0',
           '_': 'minus', '+': 'equal', ':': 'semicolon', '"': 'apostrophe', '<': 'comma', '>': 'dot', '?': 'slash',
           '|': 'backslash', '{': 'bracket_left', '}': 'bracket_right', '~': 'grave_accent'}


def key_for(c):
    if c in KEYS: return KEYS[c]
    if c in SHIFTED: return 'shift-' + KEYS.get(SHIFTED[c], SHIFTED[c])
    if c.isupper(): return 'shift-' + c.lower()
    return c


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('iso')
    ap.add_argument('--expect', action='append', default=[])
    ap.add_argument('--reject', action='append', default=[], help='fail if this text appears')
    ap.add_argument('--type', action='append', default=[], help='command typed into the guest after boot')
    ap.add_argument('--boot-wait', type=float, default=8.0)
    ap.add_argument('--cmd-wait', type=float, default=3.0)
    ap.add_argument('--timeout', type=float, default=60.0)
    ap.add_argument('--ram', type=int, default=256)
    ap.add_argument('--usb', action='store_true', help='attach usb-kbd + usb-mouse (qemu-xhci) in addition to PS/2')
    ap.add_argument('--nic', default=None, help='network model: e1000 | virtio-net-pci | none (default: QEMU default NIC)')
    ap.add_argument('--tablet', action='store_true', help='attach usb-tablet (absolute pointer)')
    ap.add_argument('--bios', action='store_true', help='boot with legacy BIOS (SeaBIOS + GRUB) instead of UEFI/OVMF')
    ap.add_argument('--usbdisk', action='store_true', help='with --bios: boot the ISO as a hard disk (hybrid MBR, like a USB stick)')
    ap.add_argument('--hdd', action='store_true', help='treat the image as a hard disk (UEFI or --bios), e.g. an installed system')
    ap.add_argument('--keep-log', default='')
    ap.add_argument('--qemu-args', default='', help='extra QEMU arguments (shell-quoted), e.g. extra disks')
    a = ap.parse_args()

    code = os.environ.get('OVMF_CODE', '/usr/share/OVMF/OVMF_CODE_4M.fd')
    vars_src = os.environ.get('OVMF_VARS', '/usr/share/OVMF/OVMF_VARS_4M.fd')
    if not (a.bios or os.path.exists(code)) or not shutil.which('qemu-system-x86_64'):
        print('qemu-system-x86_64 / OVMF not found', file=sys.stderr); return 2
    tmp = tempfile.mkdtemp(prefix='tkqemu')
    vars_ = os.path.join(tmp, 'vars.fd')
    if not a.bios: shutil.copy(vars_src, vars_)
    ser = os.path.join(tmp, 'serial.log'); mon = os.path.join(tmp, 'mon.sock')
    cmd = ['qemu-system-x86_64', '-machine', 'q35' + (',i8042=off' if os.environ.get('NO_PS2') else ''), '-m', str(a.ram), '-display', 'none', '-no-reboot',
           '-serial', 'file:' + ser, '-monitor', 'unix:%s,server,nowait' % mon,
           ]
    if not a.bios: cmd += ['-drive', 'if=pflash,format=raw,readonly=on,file=' + code, '-drive', 'if=pflash,format=raw,file=' + vars_]
    cmd += ['-drive', 'file=%s,format=raw,if=ide,media=disk' % a.iso] if ((a.bios and a.usbdisk) or a.hdd) else ['-cdrom', a.iso, '-boot', 'd']
    if a.nic is None and os.environ.get('NIC_EXTRA'): a.nic = 'e1000'
    if a.nic == 'none': cmd += ['-nic', 'none']
    elif a.nic: cmd += ['-nic', 'user,model=' + a.nic + os.environ.get('NIC_EXTRA', '')]
    if a.usb: cmd += ['-device', 'qemu-xhci', '-device', 'usb-kbd', '-device', 'usb-mouse']
    if a.tablet: cmd += ['-device', 'qemu-xhci', '-device', 'usb-tablet']
    import shlex
    cmd += shlex.split(a.qemu_args)
    p = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    start = time.time()

    def log():
        try: return open(ser, 'rb').read().decode('latin1')
        except OSError: return ''

    for _ in range(50):
        if os.path.exists(mon): break
        time.sleep(0.1)
    s = socket.socket(socket.AF_UNIX); s.connect(mon); s.settimeout(2)
    try: s.recv(4096)
    except Exception: pass

    def hmp(c):
        s.sendall((c + '\n').encode())
        time.sleep(0.04)
        try: s.recv(65536)
        except Exception: pass

    def type_line(t):
        for ch in t + '\n': hmp('sendkey ' + key_for(ch))

    time.sleep(a.boot_wait)
    for t in a.type:
        if time.time() - start > a.timeout: break
        type_line(t)
        time.sleep(a.cmd_wait)
    # give the guest the remainder of the window to finish
    while time.time() - start < a.timeout and not all(e in log() for e in a.expect):
        time.sleep(0.5)
        if p.poll() is not None: break
    out = log()
    p.terminate()
    try: p.wait(5)
    except Exception: p.kill()
    err = (p.stderr.read() or b'').decode(errors='replace').strip()
    clean = ''.join(ch for ch in out if ch == '\n' or ch == '\t' or ' ' <= ch <= '~')
    print(clean[-6000:])
    if a.keep_log: open(a.keep_log, 'w').write(out)
    missing = [e for e in a.expect if e not in out]
    bad = [r for r in a.reject if r in out]
    if err: print('--- qemu stderr ---\n' + err[-500:])
    for m in missing: print('MISSING: ' + m)
    for b in bad: print('REJECTED TEXT PRESENT: ' + b)
    shutil.rmtree(tmp, ignore_errors=True)
    return 1 if (missing or bad) else 0


if __name__ == '__main__':
    sys.exit(main())
