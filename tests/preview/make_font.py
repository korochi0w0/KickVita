#!/usr/bin/env python3
"""font.bin for the host preview: DejaVu Sans glyphs (ASCII) at 36 px"""
from PIL import Image, ImageDraw, ImageFont
import struct
S = 36
f = ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", S)
asc, _ = f.getmetrics()
with open("font.bin", "wb") as out:
    for ch in range(32, 127):
        c = chr(ch)
        x0, y0, x1, y1 = f.getbbox(c) or (0, 0, 0, 0)
        w, h = max(0, x1 - x0), max(0, y1 - y0)
        out.write(struct.pack("<fiiii", f.getlength(c), x0, y0 - asc, w, h))
        if w and h:
            im = Image.new("L", (w, h), 0)
            ImageDraw.Draw(im).text((-x0, -y0), c, font=f, fill=255)
            out.write(im.tobytes())
