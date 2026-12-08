#!/usr/bin/env python3
"""Pack a directory into a GNU tar initrd (symlinks preserved, root-owned, deterministic order)."""
import os, sys, tarfile
src, out = sys.argv[1], sys.argv[2]
def norm(ti):
    ti.uid = ti.gid = 0; ti.uname = ti.gname = "root"; ti.mtime = 0
    return ti
with tarfile.open(out, "w", format=tarfile.GNU_FORMAT) as t:
    for root, dirs, files in os.walk(src):
        dirs.sort()
        for n in sorted(dirs + files):
            p = os.path.join(root, n)
            t.add(p, arcname=os.path.relpath(p, src), recursive=False, filter=norm)
