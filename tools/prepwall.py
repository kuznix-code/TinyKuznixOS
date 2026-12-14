#!/usr/bin/env python3
"""Fit source artwork to 1920x1080 JPEGs for assets/wallpapers (sources are not kept in the repo).
usage: prepwall.py NAME=SRC [NAME=SRC ...]   - 16:9 sources are scaled, taller ones centre-cropped,
wider ones (e.g. ultrawide) are extended top/bottom with their own edge rows so nothing is cut off."""
import sys
from PIL import Image
W, H = 1920, 1080
for a in sys.argv[1:]:
    name, path = a.split('=', 1)
    im = Image.open(path).convert('RGB')
    r = im.width / im.height
    if r > 16 / 9 + 0.01:   # wider: fit width, pad with edge rows
        nh = round(W * im.height / im.width)
        s = im.resize((W, nh), Image.LANCZOS)
        out = Image.new('RGB', (W, H)); top = (H - nh) // 2
        out.paste(s, (0, top))
        out.paste(s.crop((0, 0, W, 1)).resize((W, top)), (0, 0))
        out.paste(s.crop((0, nh - 1, W, nh)).resize((W, H - top - nh)), (0, top + nh))
    else:                   # 16:9 or taller: cover, centre crop
        nh = round(W * im.height / im.width)
        s = im.resize((W, nh), Image.LANCZOS)
        t = (nh - H) // 2
        out = s.crop((0, t, W, t + H)) if nh > H else s.resize((W, H), Image.LANCZOS)
    q = 92 if name == 'kuznix-banner' else 80
    out.save('assets/wallpapers/%s.jpg' % name, quality=q, optimize=True, subsampling=0 if name == 'kuznix-banner' else 2)
