#!/usr/bin/env python3
"""mkpayload.py OUT.tar VERSION VARIANT [--initrd FILE] [--packs DIR] NAME=PATH...

Builds a TinyKuznixOS install/update payload (see userland/tkinstall.c): a plain ustar with VERSION, the kernel and GRUB
files, optionally the base initrd and the optional-package tars (DIR/index + DIR/*.tar -> packs/...)."""
import io, os, sys, tarfile

def add(t, name, data):
    ti = tarfile.TarInfo(name); ti.size = len(data); ti.mode = 0o644; ti.mtime = 0
    t.addfile(ti, io.BytesIO(data))

def main():
    a = sys.argv[1:]
    out, version, variant = a[0], a[1], a[2]
    rest = a[3:]
    initrd = packs = None
    files = []
    i = 0
    while i < len(rest):
        if rest[i] == '--initrd': initrd = rest[i + 1]; i += 2
        elif rest[i] == '--packs': packs = rest[i + 1]; i += 2
        else: files.append(rest[i]); i += 1
    with tarfile.open(out, 'w', format=tarfile.USTAR_FORMAT) as t:
        add(t, 'VERSION', ('version=%s\nvariant=%s\n' % (version, variant)).encode())
        for f in files:
            name, path = f.split('=', 1)
            add(t, name, open(path, 'rb').read())
        if initrd: add(t, 'initrd.tar', open(initrd, 'rb').read())
        if packs and os.path.isdir(packs):
            for n in sorted(os.listdir(packs)):
                add(t, 'packs/' + n, open(os.path.join(packs, n), 'rb').read())
main()
