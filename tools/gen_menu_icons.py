#!/usr/bin/env python3
"""Draws the six turning pictures of the home menu, 32x24 bits each, into main/ui/art/menu_icons.h.

python tools/gen_menu_icons.py [preview.png]      needs: pip install pillow
"""
import math, pathlib, sys
from PIL import Image, ImageDraw

OUT = pathlib.Path(__file__).resolve().parent.parent / "main/ui/art/menu_icons.h"
W, H, K = 32, 24, 8


class Pen:
    """Drawn eight times as large, then one bit for every pixel that is at least half full."""
    def __init__(self):
        self.im = Image.new("L", (W * K, H * K), 0)
        self.d = ImageDraw.Draw(self.im)

    def dot(self, x, y, r, on=1): self.d.ellipse([(x - r) * K, (y - r) * K, (x + r) * K - 1, (y + r) * K - 1], fill=255 * on)
    def box(self, x, y, w, h, on=1, round_=0): self.d.rounded_rectangle([x * K, y * K, (x + w) * K - 1, (y + h) * K - 1], round_ * K, fill=255 * on)
    def shape(self, points, on=1): self.d.polygon([(x * K, y * K) for x, y in points], fill=255 * on)
    def line(self, points, w): self.d.line([(x * K, y * K) for x, y in points], fill=255, width=round(w * K), joint="curve")
    def arc(self, x, y, r, w, a, b): self.d.arc([(x - r) * K, (y - r) * K, (x + r) * K, (y + r) * K], a, b, fill=255, width=round(w * K))

    def bits(self):
        small = Image.new("L", (W, H), 0)            # two rows of air above and below
        small.paste(self.im.resize((W * 5 // 6, H * 5 // 6), Image.BOX), (3, 2))
        return small.point(lambda v: 255 * (v >= 128)).convert("1")


def keys(p):
    p.dot(8, 12, 8); p.dot(8, 12, 4, 0)
    p.box(15, 10, 17, 4)
    p.box(23, 14, 3, 5); p.box(29, 14, 3, 4)


def remote(p):
    p.box(9, 0, 14, 24, round_=3)
    p.dot(16, 7, 5, 0); p.dot(16, 7, 2)
    for y in (14, 18):
        for x in (12, 17): p.box(x, y, 3, 2, 0)


def wifi(p):
    p.dot(16, 21, 3)
    for r in (8.5, 14.5, 20.5): p.arc(16, 21.5, r, 3, 226, 314)


def bluetooth(p):
    p.line([(9, 6.5), (22, 17), (16, 22.3), (16, 1.7), (22, 7), (9, 17.5)], 2.6)


def tools(p):
    p.box(10, 0, 12, 3)
    p.shape([(12, 3), (20, 3), (20, 9), (28, 22), (27, 24), (5, 24), (4, 22), (12, 9)])
    p.shape([(14.5, 3), (17.5, 3), (17.5, 10), (20, 14), (12, 14), (14.5, 10)], 0)
    p.dot(13, 18, 1.5, 0); p.dot(19, 20, 1.5, 0)


def settings(p):
    for i in range(8):
        a = i * math.pi / 4
        c, s = math.cos(a), math.sin(a)
        p.shape([(16 + r * c - t * s, 12 + r * s + t * c) for r, t in ((6, -3), (12, -2), (12, 2), (6, 3))])
    p.dot(16, 12, 9); p.dot(16, 12, 4, 0)


ICONS = [keys, remote, wifi, bluetooth, tools, settings]


def main():
    text, sheet = [], Image.new("1", (W * 6 + 28, H + 4))
    for i, draw in enumerate(ICONS):
        pen = Pen()
        draw(pen)
        im = pen.bits()
        sheet.paste(im, (2 + i * (W + 4), 2))
        rows = [sum(1 << 31 - x for x in range(W) if im.getpixel((x, y))) for y in range(H)]
        text.append(f"    {{ {', '.join(f'0x{r:08X}' for r in rows)} }},   // {draw.__name__}")
    OUT.write_text("// Written by tools/gen_menu_icons.py. Bit 31 is the left pixel.\n#pragma once\n#include <stdint.h>\n\n"
                   f"static const uint32_t MENU_ICONS[6][{H}] = {{\n" + "\n".join(text) + "\n};\n")
    if len(sys.argv) > 1:
        sheet.resize((sheet.width * 8, sheet.height * 8), Image.NEAREST).convert("L").save(sys.argv[1])


if __name__ == "__main__":
    main()
