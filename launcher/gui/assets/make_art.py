#!/usr/bin/env python3
"""make_art.py — the launcher's own Steam library artwork (procedural; no game art, logos or fonts).

Writes steam_grid.png (920x430), steam_portrait.png (600x900), steam_hero.png (1920x620), steam_logo.png (675x200,
transparent) and icon.png (256x256) beside this script: a night-sky gradient, four "elemental stones" (diamonds in
fire / water / wind / earth colours) and the text "Fortune Summoners Mods" in the bundled DejaVu Sans.
Deterministic: re-running gives the same files.  Needs Pillow:  python3 launcher/gui/assets/make_art.py
"""
import math, os, random
from PIL import Image, ImageDraw, ImageFilter, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
FONT = os.path.join(HERE, 'DejaVuSans.ttf')
STONES = [(232, 86, 64), (70, 150, 235), (90, 200, 120), (225, 180, 70)]   # fire, water, wind, earth
TOP, BOTTOM = (18, 16, 48), (70, 36, 92)
GOLD = (243, 214, 140)


def sky(w, h, seed):
    im = Image.new('RGB', (w, h))
    px = im.load()
    for y in range(h):
        t = y / max(1, h - 1)
        c = tuple(int(TOP[i] + (BOTTOM[i] - TOP[i]) * t) for i in range(3))
        for x in range(w):
            px[x, y] = c
    d = ImageDraw.Draw(im)
    r = random.Random(seed)
    for _ in range(w * h // 2500):
        x, y = r.randrange(w), r.randrange(h)
        b = r.randrange(120, 255)
        s = r.choice([0, 0, 0, 1])
        d.ellipse([x - s, y - s, x + s, y + s], fill=(b, b, min(255, b + 20)))
    return im


def stones(im, cx, cy, size):
    """Four glowing diamonds on a ring."""
    glow = Image.new('RGBA', im.size, (0, 0, 0, 0))
    g = ImageDraw.Draw(glow)
    layer = Image.new('RGBA', im.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    ring = size * 1.25
    d.ellipse([cx - ring, cy - ring, cx + ring, cy + ring], outline=GOLD + (150,), width=max(2, int(size / 18)))
    for i, col in enumerate(STONES):
        a = -math.pi / 2 + i * math.pi / 2
        x, y = cx + math.cos(a) * ring, cy + math.sin(a) * ring
        s = size * 0.42
        pts = [(x, y - s * 1.3), (x + s, y), (x, y + s * 1.3), (x - s, y)]
        g.ellipse([x - s * 1.8, y - s * 1.8, x + s * 1.8, y + s * 1.8], fill=col + (110,))
        d.polygon(pts, fill=col + (255,), outline=(255, 255, 255, 200))
        d.polygon([(x, y - s * 1.3), (x + s * 0.5, y - s * 0.2), (x, y), (x - s * 0.5, y - s * 0.2)], fill=tuple(min(255, c + 80) for c in col) + (255,))
    glow = glow.filter(ImageFilter.GaussianBlur(size / 3))
    out = im.convert('RGBA')
    out.alpha_composite(glow)
    out.alpha_composite(layer)
    return out


def text(im, xy, s, size, anchor='mm', fill=GOLD + (255,)):
    f = ImageFont.truetype(FONT, size)
    shadow = Image.new('RGBA', im.size, (0, 0, 0, 0))
    ImageDraw.Draw(shadow).text((xy[0] + size // 18, xy[1] + size // 14), s, font=f, anchor=anchor, fill=(0, 0, 0, 170))
    im.alpha_composite(shadow.filter(ImageFilter.GaussianBlur(max(1, size // 20))))
    ImageDraw.Draw(im).text(xy, s, font=f, anchor=anchor, fill=fill)


def save(im, name):
    im.save(os.path.join(HERE, name), optimize=True)
    print(name, im.size)


def main():
    # horizontal capsule 920x430
    im = stones(sky(920, 430, 1), 170, 215, 80)
    text(im, (590, 170), 'Fortune', 74)
    text(im, (590, 250), 'Summoners', 74)
    text(im, (590, 330), 'MODS', 40, fill=(235, 228, 214, 255))
    save(im.convert('RGB'), 'steam_grid.png')
    # portrait 600x900
    im = stones(sky(600, 900, 2), 300, 330, 110)
    text(im, (300, 620), 'Fortune', 80)
    text(im, (300, 710), 'Summoners', 80)
    text(im, (300, 800), 'MODS', 46, fill=(235, 228, 214, 255))
    save(im.convert('RGB'), 'steam_portrait.png')
    # hero 1920x620 (Steam lays the logo over it: keep the centre quiet)
    im = stones(sky(1920, 620, 3), 1560, 310, 120)
    save(im.convert('RGB'), 'steam_hero.png')
    # logo 675x200, transparent
    im = Image.new('RGBA', (675, 200), (0, 0, 0, 0))
    text(im, (337, 78), 'Fortune Summoners', 62)
    text(im, (337, 150), 'MODS', 40, fill=(235, 228, 214, 255))
    save(im, 'steam_logo.png')
    # icon 256x256
    im = stones(sky(256, 256, 4), 128, 128, 70)
    save(im.convert('RGB'), 'icon.png')


if __name__ == '__main__':
    main()
