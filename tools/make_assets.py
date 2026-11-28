#!/usr/bin/env python3
"""Draws KickVita's icon and LiveArea images: an original fan-made mark (a chat bubble with a play button and
"live" waves), not Kick's logo. LiveArea files are 8-bit palette PNGs (the Vita requires it); assets/logo.png is
the full-colour version the app draws in its header."""
import math
import os
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
LIME = (124, 255, 60)
TEAL = (0, 214, 170)
DARK = (12, 16, 18)
PANEL = (24, 28, 30)


def font(size, bold=True):
    names = ["DejaVuSans-Bold.ttf", "DejaVuSans.ttf"] if bold else ["DejaVuSans.ttf"]
    for n in names:
        p = "/usr/share/fonts/truetype/dejavu/" + n
        if os.path.exists(p):
            return ImageFont.truetype(p, size)
    return ImageFont.load_default()


def gradient(size, c0, c1):
    """diagonal gradient"""
    w, h = size
    g = Image.new("RGB", size)
    px = g.load()
    for y in range(h):
        for x in range(w):
            t = (x / w * 0.6 + y / h * 0.4)
            px[x, y] = tuple(int(c0[i] + (c1[i] - c0[i]) * t) for i in range(3))
    return g


def mark(size, bg=None):
    """the KickVita mark, size x size, RGBA (transparent outside unless bg)"""
    S = size * 4                                     # supersampled
    im = Image.new("RGBA", (S, S), bg + (255,) if bg else (0, 0, 0, 0))
    # the bubble: a rounded square with a tail at the bottom left, filled with the gradient
    shape = Image.new("L", (S, S), 0)
    d = ImageDraw.Draw(shape)
    m = int(S * 0.10)
    box = [m, m, S - m, S - int(S * 0.22)]
    d.rounded_rectangle(box, radius=int(S * 0.20), fill=255)
    tail = [(int(S * 0.24), box[3] - int(S * 0.04)), (int(S * 0.44), box[3] - int(S * 0.04)), (int(S * 0.18), int(S * 0.94))]
    d.polygon(tail, fill=255)
    fill = gradient((S, S), LIME, TEAL).convert("RGBA")
    im.paste(fill, (0, 0), shape)
    d = ImageDraw.Draw(im)
    # play triangle
    cx, cy = S * 0.47, (box[1] + box[3]) / 2
    r = S * 0.17
    d.polygon([(cx - r * 0.75, cy - r), (cx - r * 0.75, cy + r), (cx + r * 0.95, cy)], fill=DARK + (255,))
    # live waves (top right)
    wx, wy = S * 0.70, S * 0.31
    for k, rr in enumerate((S * 0.07, S * 0.12)):
        d.arc([wx - rr, wy - rr, wx + rr, wy + rr], start=-70, end=10, fill=DARK + (255,), width=max(2, int(S * 0.028)))
    d.ellipse([wx - S * 0.025, wy - S * 0.025, wx + S * 0.025, wy + S * 0.025], fill=(235, 40, 40, 255))
    return im.resize((size, size), Image.LANCZOS)


def save_p(img, path):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    img.convert("RGB").quantize(colors=255, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE).save(path, optimize=True)


def main():
    # app icon: the mark on a dark rounded tile
    icon = Image.new("RGB", (128, 128), DARK)
    m = mark(116)
    icon.paste(m, (6, 8), m)
    save_p(icon, os.path.join(ROOT, "sce_sys/icon0.png"))

    # full-colour mark for the app's header
    os.makedirs(os.path.join(ROOT, "assets"), exist_ok=True)
    mark(128).save(os.path.join(ROOT, "assets/logo.png"))

    # LiveArea background
    bg = gradient((840, 500), (14, 20, 20), (8, 10, 12))
    d = ImageDraw.Draw(bg)
    for i in range(-500, 840, 34):
        d.line([(i, 500), (i + 500, 0)], fill=(18, 26, 25), width=12)
    glow = Image.new("RGBA", (840, 500), (0, 0, 0, 0))
    ImageDraw.Draw(glow).ellipse([40, 110, 300, 370], fill=(80, 255, 120, 60))
    glow = glow.filter(ImageFilter.GaussianBlur(40))
    bg = Image.alpha_composite(bg.convert("RGBA"), glow)
    mk = mark(220)
    bg.paste(mk, (60, 132), mk)
    d = ImageDraw.Draw(bg)
    f = font(80)
    d.text((310, 150), "Kick", font=f, fill=(255, 255, 255))
    w = d.textlength("Kick", font=f)
    d.text((310 + w + 4, 150), "Vita", font=f, fill=LIME)
    d.text((314, 258), "Live streams, chat & emotes", font=font(28, False), fill=(175, 182, 184))
    d.text((314, 300), "Fan-made, unofficial client", font=font(21, False), fill=(110, 118, 120))
    save_p(bg, os.path.join(ROOT, "sce_sys/livearea/contents/bg.png"))

    # the Start button
    st = Image.new("RGB", (280, 158), PANEL)
    d = ImageDraw.Draw(st)
    d.rounded_rectangle([0, 0, 279, 157], radius=18, outline=TEAL, width=4)
    mk = mark(96)
    st.paste(mk, (18, 31), mk)
    d.text((122, 50), "Watch", font=font(34), fill=(255, 255, 255))
    d.text((124, 92), "KickVita", font=font(22), fill=LIME)
    save_p(st, os.path.join(ROOT, "sce_sys/livearea/contents/startup.png"))


if __name__ == "__main__":
    main()
