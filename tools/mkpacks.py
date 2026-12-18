#!/usr/bin/env python3
"""mkpacks.py --out DIR --alpine 3.25 [--base-rootfs DIR] [--mirror URL] [--arch x86_64] PACKAGE...

Build-time helper for the installer's optional Alpine packages.  For every requested package it resolves the
dependency closure against Alpine's APKINDEX (minus whatever the base rootfs already has), downloads the .apk files,
verifies each one against the APKINDEX checksum, and writes DIR/<pkg>.tar (the package's files, ready to be merged into
the initrd) plus DIR/index:

    select <name> <description>        shown by tkinstall (the packages you asked for)
    pack <name> <required packs...>    every pack, with its direct dependencies

Needs network access to the Alpine mirror (https://dl-cdn.alpinelinux.org/alpine by default; file:// mirrors work too)."""
import argparse, base64, gzip, hashlib, io, os, re, sys, tarfile, urllib.request, zlib

def fetch(url):
    last = None
    for i in range(4):
        try:
            with urllib.request.urlopen(url, timeout=60) as r:
                return r.read()
        except Exception as e:  # noqa: BLE001
            last = e
    sys.exit('mkpacks: cannot fetch %s: %s' % (url, last))

def parse_index(raw):
    with tarfile.open(fileobj=io.BytesIO(raw), mode='r:gz') as t:
        text = t.extractfile('APKINDEX').read().decode('utf-8', 'replace')
    pk = {}
    for block in text.split('\n\n'):
        d = {}
        for line in block.splitlines():
            if len(line) > 2 and line[1] == ':':
                d.setdefault(line[0], line[2:])
        if 'P' in d:
            pk[d['P']] = d
    return pk

def dep_name(d):
    d = d.lstrip('!')
    return re.split(r'[<>=~]', d, maxsplit=1)[0]

def installed_names(rootfs):
    have = set()
    db = os.path.join(rootfs, 'lib/apk/db/installed')
    if os.path.exists(db):
        for line in open(db, encoding='utf-8', errors='replace'):
            if line.startswith('P:'): have.add(line[2:].strip())
            elif line.startswith('p:'): have.update(dep_name(x) for x in line[2:].split())
    return have

def split_members(data):
    """an .apk is concatenated gzip members: [signature], control, data -> list of (compressed bytes, decompressed bytes)"""
    out = []
    while data:
        d = zlib.decompressobj(31)
        raw = d.decompress(data)
        used = len(data) - len(d.unused_data)
        out.append((data[:used], raw))
        data = d.unused_data
    return out

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', required=True)
    ap.add_argument('--alpine', default='3.25')
    ap.add_argument('--mirror', default=os.environ.get('ALPINE_MIRROR', 'https://dl-cdn.alpinelinux.org/alpine'))
    ap.add_argument('--arch', default='x86_64')
    ap.add_argument('--base-rootfs')
    ap.add_argument('--repos', default='main,community')
    ap.add_argument('--keys-only', action='store_true', help="only extract Alpine's package signing keys (alpine-keys) into --out")
    ap.add_argument('names', nargs='*')
    a = ap.parse_args()
    if a.keys_only:
        idx = parse_index(fetch('%s/v%s/main/%s/APKINDEX.tar.gz' % (a.mirror, a.alpine, a.arch)))
        d = idx.get('alpine-keys') or sys.exit('mkpacks: alpine-keys not found')
        raw = fetch('%s/v%s/main/%s/alpine-keys-%s.apk' % (a.mirror, a.alpine, a.arch, d['V']))
        os.makedirs(a.out, exist_ok=True)
        n = 0
        with tarfile.open(fileobj=io.BytesIO(split_members(raw)[-1][1]), mode='r:') as t:
            for m in t:
                if m.isreg() and m.name.startswith('etc/apk/keys/'):
                    open(os.path.join(a.out, os.path.basename(m.name)), 'wb').write(t.extractfile(m).read()); n += 1
        print('mkpacks: %d signing keys -> %s' % (n, a.out))
        return
    if not a.names: sys.exit('mkpacks: no package names given')

    base = installed_names(a.base_rootfs) if a.base_rootfs else set()
    pkgs, repo_of, provider = {}, {}, {}
    for repo in a.repos.split(','):
        url = '%s/v%s/%s/%s/APKINDEX.tar.gz' % (a.mirror, a.alpine, repo, a.arch)
        for n, d in parse_index(fetch(url)).items():
            if n in pkgs: continue
            pkgs[n] = d; repo_of[n] = repo
    for n, d in pkgs.items():
        provider.setdefault(n, n)
        for p in d.get('p', '').split():
            provider.setdefault(dep_name(p), n)
    # a name that is a real package wins over a virtual provider
    for n in pkgs: provider[n] = n

    def resolve(dep):
        n = dep_name(dep)
        if dep.startswith('!') or n in base: return None
        if n not in provider:
            if n.startswith(('so:', 'cmd:', 'pc:')):
                sys.exit('mkpacks: nothing provides %s' % dep)
            sys.exit('mkpacks: unknown package or dependency %s' % dep)
        return provider[n]

    need, order, deps_of = set(), [], {}
    def visit(n):
        if n in need: return
        need.add(n)
        direct = []
        for dep in pkgs[n].get('D', '').split():
            r = resolve(dep)
            if r and r != n and r not in direct: direct.append(r)
        deps_of[n] = direct
        for r in direct: visit(r)
        order.append(n)
    for n in a.names:
        if n not in pkgs: sys.exit('mkpacks: package %s not found in Alpine %s' % (n, a.alpine))
        if n in base: print('mkpacks: %s is already in the base rootfs' % n); continue
        visit(n)

    os.makedirs(a.out, exist_ok=True)
    for n in order:
        d = pkgs[n]
        fn = '%s-%s.apk' % (n, d['V'])
        raw = fetch('%s/v%s/%s/%s/%s' % (a.mirror, a.alpine, repo_of[n], a.arch, fn))
        members = split_members(raw)
        if len(members) < 2: sys.exit('mkpacks: %s is not a valid apk' % fn)
        ctl = members[-2][0]  # the control segment is the one right before the data segment
        want = d.get('C', '')
        if want.startswith('Q1'):
            got = 'Q1' + base64.b64encode(hashlib.sha1(ctl).digest()).decode()
            if got != want: sys.exit('mkpacks: checksum mismatch for %s (%s != %s)' % (fn, got, want))
        elif want:
            sys.exit('mkpacks: unsupported checksum format %r for %s' % (want, fn))
        data = members[-1][1]
        out = os.path.join(a.out, n + '.tar')
        with tarfile.open(fileobj=io.BytesIO(data), mode='r:') as src, tarfile.open(out, 'w', format=tarfile.GNU_FORMAT) as dst:
            for m in src:
                if m.name.startswith('.'): continue  # .PKGINFO, .post-install, ...: apk metadata, not files
                m.uid = m.gid = 0; m.uname = m.gname = 'root'; m.mtime = 0
                dst.addfile(m, src.extractfile(m) if m.isreg() else None)
        print('mkpacks: %-24s %-12s %6d KiB  (%s)' % (n, d['V'], os.path.getsize(out) // 1024, ', '.join(deps_of[n]) or 'no deps'))
    with open(os.path.join(a.out, 'index'), 'w') as f:
        for n in a.names:
            if n in need: f.write('select %s %s\n' % (n, pkgs[n].get('T', n)))
        for n in order: f.write('pack %s %s\n' % (n, ' '.join(deps_of[n])))

main()
