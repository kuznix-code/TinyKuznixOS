#!/usr/bin/env python3
"""Draw the procedural wallpapers (no source artwork) into assets/wallpapers as py-*.jpg.
usage: python3 tools/genwall.py [NAME ...]     deterministic: the same names give the same pictures."""
import math, os, random, sys, zlib
from PIL import Image, ImageChops, ImageDraw, ImageFilter

W, H = 1920, 1080
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'assets', 'wallpapers')

def mix(a, b, t): return tuple(int(x + (y - x) * t) for x, y in zip(a, b))

def ramp(stops, t):
    t = min(max(t, 0.0), 1.0) * (len(stops) - 1)
    i = min(int(t), len(stops) - 2)
    return mix(stops[i], stops[i + 1], t - i)

def vgrad(stops):
    col = Image.new('RGB', (1, H))
    col.putdata([ramp(stops, y / (H - 1)) for y in range(H)])
    return col.resize((W, H))

def glow(img, x, y, r, colour, strength=1.0):
    m = Image.new('L', (W // 8, H // 8), 0)
    ImageDraw.Draw(m).ellipse([(x - r) / 8, (y - r) / 8, (x + r) / 8, (y + r) / 8], fill=int(255 * strength))
    m = m.filter(ImageFilter.GaussianBlur(r / 20)).resize((W, H), Image.BILINEAR)
    img.paste(Image.new('RGB', (W, H), colour), (0, 0), m)

def stars(d, rnd, n, ymax=H):
    for _ in range(n):
        x, y, v = rnd.randrange(W), rnd.randrange(ymax), rnd.randrange(90, 256)
        d.ellipse([x, y, x + rnd.choice((1, 1, 2, 3)), y + 2], fill=(v, v, v))

def hills(d, rnd, layers, base, step, amp, top, bottom):
    for i in range(layers):
        p, q = rnd.random() * 7, rnd.random() * 7
        pts = [(x, base + i * step + amp * math.sin(x / 260 + p) + amp / 2 * math.sin(x / 97 + q)) for x in range(0, W + 8, 8)]
        d.polygon(pts + [(W, H), (0, H)], fill=mix(top, bottom, i / max(1, layers - 1)))

def aurora(rnd):
    im = vgrad([(5, 8, 30), (10, 30, 50), (4, 10, 20)])
    stars(ImageDraw.Draw(im), rnd, 500)
    for c in ((40, 220, 150), (60, 150, 230), (150, 80, 220)):
        layer = Image.new('RGB', (W, H))
        d = ImageDraw.Draw(layer)
        p, base = rnd.random() * 7, rnd.randrange(200, 450)
        for x in range(0, W, 6):
            y = base + 110 * math.sin(x / 300 + p) + 40 * math.sin(x / 83 + p * 2)
            d.line([(x, y), (x, y + 150 + 90 * math.sin(x / 140 + p))], fill=mix((0, 0, 0), c, 0.5 + 0.3 * math.sin(x / 40 + p)), width=6)
        im = ImageChops.screen(im, layer.filter(ImageFilter.GaussianBlur(22)))
    hills(ImageDraw.Draw(im), rnd, 2, 900, 80, 40, (8, 18, 24), (2, 6, 10))
    return im

def sunset(rnd, sky=((35, 20, 70), (190, 60, 110), (250, 150, 80), (255, 215, 130)), land=((110, 45, 90), (20, 10, 35))):
    im = vgrad(list(sky))
    glow(im, 1250, 620, 260, (255, 225, 160), 0.8)
    d = ImageDraw.Draw(im)
    d.ellipse([1140, 510, 1360, 730], fill=(255, 238, 190))
    hills(d, rnd, 5, 660, 85, 55, *land)
    return im

def ocean(rnd):
    return sunset(rnd, ((10, 40, 90), (40, 120, 180), (170, 220, 230)), ((40, 140, 170), (3, 25, 55)))

def forest(rnd):
    im = sunset(rnd, ((150, 190, 190), (210, 225, 200), (235, 235, 205)), ((120, 160, 130), (15, 45, 35)))
    d = ImageDraw.Draw(im)
    for _ in range(170):
        x, h = rnd.randrange(W), rnd.randrange(60, 220)
        d.polygon([(x, H - h - 20), (x - h * 0.22, H), (x + h * 0.22, H)], fill=(9, 30 + rnd.randrange(18), 26))
    return im

def space(rnd):
    im = vgrad([(4, 4, 16), (14, 8, 34)])
    for _ in range(9):
        glow(im, rnd.randrange(W), rnd.randrange(H), rnd.randrange(160, 420), rnd.choice([(90, 40, 140), (30, 70, 140), (140, 40, 90)]), 0.35)
    d = ImageDraw.Draw(im)
    stars(d, rnd, 1400)
    d.ellipse([1360, 180, 1620, 440], fill=(196, 120, 90))
    d.arc([1250, 250, 1730, 370], -20, 200, fill=(225, 200, 170), width=9)
    return im

def synthwave(rnd):
    im = vgrad([(15, 5, 40), (80, 15, 90), (220, 60, 120), (20, 5, 35), (10, 2, 20)])
    d = ImageDraw.Draw(im)
    stars(d, rnd, 250, 380)
    for y in range(240, 540):
        half = math.sqrt(max(0, 180 ** 2 - (y - 420) ** 2)) if y > 240 else 0
        if y < 420 or (y // 12) % 2:
            d.line([(960 - half, y), (960 + half, y)], fill=mix((255, 230, 90), (255, 60, 140), (y - 240) / 300))
    d.rectangle([0, 540, W, H], fill=(18, 4, 32))
    for i in range(1, 16):
        y = 540 + i * i * 2.4
        d.line([(0, y), (W, y)], fill=(230, 60, 220), width=2)
    for k in range(-20, 21):
        d.line([(960 + k * 40, 540), (960 + k * 260, H)], fill=(230, 60, 220), width=2)
    return im

def waves(rnd, stops=((8, 24, 58), (0, 120, 170), (110, 220, 210))):
    im = vgrad([stops[0], mix(stops[0], stops[1], 0.4)])
    d = ImageDraw.Draw(im, 'RGBA')
    for i in range(9):
        p = rnd.random() * 7
        pts = [(x, 420 + i * 70 + 60 * math.sin(x / (220 + i * 18) + p)) for x in range(0, W + 8, 8)]
        d.polygon(pts + [(W, H), (0, H)], fill=ramp(list(stops), i / 8) + (170,))
    return im

def ember(rnd): return waves(rnd, ((28, 8, 10), (170, 40, 30), (255, 180, 70)))
def mint(rnd): return waves(rnd, ((12, 40, 38), (40, 140, 110), (205, 245, 205)))

def lowpoly(rnd, stops=((20, 30, 80), (90, 60, 160), (230, 110, 140))):
    im = Image.new('RGB', (W, H))
    d = ImageDraw.Draw(im)
    s = 160
    pts = [[(x * s + rnd.randrange(-55, 55), y * s + rnd.randrange(-55, 55)) for x in range(-1, W // s + 3)] for y in range(-1, H // s + 3)]
    for y in range(len(pts) - 1):
        for x in range(len(pts[0]) - 1):
            a, b, c, e = pts[y][x], pts[y][x + 1], pts[y + 1][x], pts[y + 1][x + 1]
            for tri in ((a, b, c), (b, e, c)):
                t = (sum(p[0] for p in tri) / W + sum(p[1] for p in tri) / H) / 6 + rnd.uniform(-0.06, 0.06)
                d.polygon(tri, fill=ramp(list(stops), t))
    return im

def glacier(rnd): return lowpoly(rnd, ((12, 34, 60), (60, 130, 170), (220, 242, 250)))

def circuit(rnd):
    im = Image.new('RGB', (W, H), (6, 26, 22))
    d = ImageDraw.Draw(im)
    for _ in range(260):
        x, y = rnd.randrange(0, W, 24), rnd.randrange(0, H, 24)
        c = rnd.choice([(30, 120, 90), (40, 160, 110), (190, 160, 70)])
        for _ in range(rnd.randrange(2, 7)):
            dx, dy = rnd.choice([(1, 0), (-1, 0), (0, 1), (0, -1), (1, 1)])
            n = rnd.randrange(1, 6) * 24
            d.line([(x, y), (x + dx * n, y + dy * n)], fill=c, width=3)
            x, y = x + dx * n, y + dy * n
        d.ellipse([x - 6, y - 6, x + 6, y + 6], outline=c, width=3)
    return im

def hexgrid(rnd):
    im = Image.new('RGB', (W, H), (12, 14, 22))
    d = ImageDraw.Draw(im)
    r = 54
    for row in range(-1, int(H / (r * 1.5)) + 2):
        for col in range(-1, int(W / (r * 1.732)) + 2):
            x, y = col * r * 1.732 + (row % 2) * r * 0.866, row * r * 1.5
            glowv = max(0, 1 - math.hypot(x - 1300, y - 380) / 1100)
            d.polygon([(x + (r - 4) * math.sin(k * math.pi / 3), y + (r - 4) * math.cos(k * math.pi / 3)) for k in range(6)],
                      fill=mix((20, 24, 36), (60, 110, 220), glowv * rnd.uniform(0.4, 1.0)))
    return im

def bubbles(rnd):
    im = vgrad([(250, 214, 224), (196, 214, 250), (204, 244, 232)])
    d = ImageDraw.Draw(im, 'RGBA')
    for _ in range(90):
        x, y, r = rnd.randrange(W), rnd.randrange(H), rnd.randrange(20, 170)
        d.ellipse([x - r, y - r, x + r, y + r], fill=(255, 255, 255, rnd.randrange(30, 90)), outline=(255, 255, 255, 150), width=2)
    return im

def rings(rnd):
    im = vgrad([(16, 18, 28), (36, 24, 48)])
    d = ImageDraw.Draw(im)
    for i in range(34, 0, -1):
        r = i * 46
        a = rnd.randrange(360)
        d.arc([1400 - r, 760 - r, 1400 + r, 760 + r], a, a + rnd.randrange(90, 300),
              fill=ramp([(255, 120, 90), (170, 90, 230), (60, 190, 230)], i / 34), width=rnd.choice((4, 9, 16)))
    return im

ALL = {f.__name__: f for f in (aurora, sunset, ocean, forest, space, synthwave, waves, ember, mint, lowpoly, glacier, circuit, hexgrid, bubbles, rings)}

if __name__ == '__main__':
    for name in sys.argv[1:] or ALL:
        im = ALL[name](random.Random(zlib.crc32(name.encode())))
        im.save(os.path.join(OUT, 'py-%s.jpg' % name), quality=80, optimize=True)
        print('py-%s.jpg' % name)
