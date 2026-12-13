#!/usr/bin/env python3
"""Convert wallpaper images to .tkw (magic 'TKW1', u32 w, u32 h, w*h little-endian 0x00RRGGBB pixels). usage: mkwall.py SRC_DIR OUT_DIR"""
import os, struct, sys
from PIL import Image
src, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
for f in sorted(os.listdir(src)):
    n, e = os.path.splitext(f)
    if e.lower() not in ('.png', '.jpg', '.jpeg'): continue
    im = Image.open(os.path.join(src, f)).convert('RGB').resize((320, 180), Image.LANCZOS)
    w, h = im.size
    data = im.get_flattened_data() if hasattr(im, 'get_flattened_data') else im.getdata()
    px = b''.join(struct.pack('<I', (r << 16) | (g << 8) | b) for r, g, b in data)
    open(os.path.join(out, n + '.tkw'), 'wb').write(b'TKW1' + struct.pack('<II', w, h) + px)
