#!/usr/bin/env python3
"""Puts the frames of clips.py together into docs/images: banner, clips, gallery, diagram, icon.

  python3 tools/readme/clips.py && python tools/readme/assets.py [NAME...]      needs: pip install pillow numpy
  Fonts come from tools/gen_fonts.py (build-host/font-src). The badge is FoloToy's product picture with the screen redrawn.
"""
import pathlib, sys
from concurrent.futures import ProcessPoolExecutor
import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageFont

ROOT = pathlib.Path(__file__).resolve().parents[2]
FILMS, FONTS, OUT = ROOT / "build-host/readme", ROOT / "build-host/font-src", ROOT / "docs/images"
RED, INK, PAPER, GREY = (240, 40, 20), (10, 10, 10), (255, 255, 255), (150, 150, 150)
MS = 60


def frames(lang, clip):
    """The frames of a clip, equal neighbours joined: [(picture, ms)]."""
    out = []
    for p in sorted((FILMS / lang / clip).glob("*.png")):
        im = Image.open(p).convert("RGB")
        if out and out[-1][0].tobytes() == im.tobytes():
            out[-1][1] += MS
        else:
            out.append([im, MS])
    return out


def big(im, k):
    return im.resize((im.width * k, im.height * k), Image.NEAREST)


def rounded(size, r):
    m = Image.new("L", (size[0] * 4, size[1] * 4), 0)
    ImageDraw.Draw(m).rounded_rectangle((0, 0, size[0] * 4 - 1, size[1] * 4 - 1), r * 4, fill=255)
    return m.resize(size, Image.LANCZOS)


def words(text, k, colour, wide=False, bold=False):
    """One line of pixel text, k image pixels for a font pixel."""
    f = ImageFont.truetype(str(FONTS / ("departure.otf" if wide else "fusion-12.ttf")), 11 if wide else 12)
    x0, y0, x1, y1 = f.getbbox(text)
    m = Image.new("1", (x1 + 2, 18), 0)
    d = ImageDraw.Draw(m)
    d.fontmode = "1"
    d.text((0, 2), text, font=f, fill=1)
    m = big(m, k)
    if bold:
        m = ImageChops.logical_or(m, ImageChops.offset(m, k if wide else k // 2, 0))
    im = Image.new("RGBA", m.size, colour + (0,))
    im.paste(Image.new("RGBA", m.size, colour + (255,)), (0, 0), m)
    return im


def save(name, pictures):
    first, ms = pictures[0][0], [p[1] for p in pictures]
    if len(pictures) == 1:
        first.save(OUT / f"{name}.png", optimize=True)
        path = OUT / f"{name}.png"
    else:
        path = OUT / f"{name}.webp"
        first.save(path, save_all=True, append_images=[p[0] for p in pictures[1:]], duration=ms, loop=0,
                   lossless=True, quality=80, method=4, kmin=99998, kmax=99999)
    return f"{path.name} {first.size} {len(pictures)} frames {path.stat().st_size // 1024} KB"


def badge(k):
    """FoloToy's picture at the size where a screen pixel is k image pixels, and where the screen goes."""
    im = Image.open(ROOT / "art/readme/badge.png").convert("RGBA")
    s = 240 * k / 284
    return im.resize((round(im.width * s), round(im.height * s)), Image.LANCZOS), (round(126 * s), round(142 * s))


def banner(lang):
    size = (1600, 800)
    y, x = np.mgrid[0:100, 0:200]
    bayer = np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]])
    dots = (0.95 - x / 150 - (100 - y) / 38) * 16 > bayer[y % 4, x % 4] + 2
    ground = np.where(dots[..., None], (205, 26, 8), RED).astype(np.uint8)
    im = big(Image.fromarray(ground), 8).convert("RGBA")
    body, at = badge(2)
    left, top = 760, -84
    shade = Image.new("RGBA", body.size, (90, 8, 0, 0))
    shade.putalpha(body.getchannel("A").point(lambda a: a * 90 // 255))
    im.alpha_composite(shade.crop((0, -top - 14, body.width, body.height)), (left + 22, 0))
    im.alpha_composite(body.crop((0, -top, body.width, body.height)), (left, 0))
    im.alpha_composite(words("KeyBox", 14, PAPER, True, True), (84, 120))
    lines = {"en": ["Your agents, your codes,", "your day. On a badge."], "zh": ["AI 干到哪了，验证码多少，", "低头看一眼胸牌就行。"]}[lang]
    for i, t in enumerate(lines):
        im.alpha_composite(words(t, 4, PAPER, bold=True), (90, 400 + i * 72))
    im.alpha_composite(words({"en": "Firmware + Mac app for FoloToy AI Passport", "zh": "FoloToy AI Passport 固件 + Mac 助手"}[lang], 2, INK, bold=True), (92, 580))
    mask, edge = rounded(size, 36), rounded((480, 640), 40)
    out = []
    for screen, ms in frames(lang, "agents"):
        f = im.copy()
        f.paste(big(screen, 2), (left + at[0], top + at[1]), edge)
        f.putalpha(mask)
        out.append((f, ms))
    return save(f"banner.{lang}", out)


def framed(screen):
    """A screen in a plain dark bezel, so that it has an edge on light and dark pages."""
    im = Image.new("RGBA", (520, 680), (0, 0, 0, 0))
    im.paste((58, 58, 58), (0, 0, 520, 680), rounded((520, 680), 58))
    im.paste((8, 8, 8), (4, 4, 516, 676), rounded((512, 672), 54))
    im.paste(big(screen, 2), (20, 20), rounded((480, 640), 40))
    return im


def clip(lang, name):
    return save(f"{name}.{lang}", [(framed(s), ms) for s, ms in frames(lang, name)])


def gallery(lang):
    names = ["menu", "pass", "ask", "status", "sonar", "finder"]
    im = Image.new("RGBA", (6 * 520 + 5 * 40, 680), (0, 0, 0, 0))
    for i, n in enumerate(names):
        im.alpha_composite(framed(frames(lang, n)[-1][0]), (i * 560, 0))
    return save(f"more.{lang}", [(im, 0)])


WIRING = {
    "en": dict(mac="YOUR MAC", link=["USB cable or", "encrypted Wi-Fi"],
               badge="BADGE", keys=["Bluetooth", "keyboard"], any="COMPUTER", cloud="CLAUDE API", key=["only with", "your own key"],
               does=["Claude Code, Codex", "speech, calendar", "keybox hub"], shows=["agents, day", "2FA, passwords", "remote, tools"], types=["codes appear as", "if you typed them"], asks=["thinks for the", "voice assistant"]),
    "zh": dict(mac="你的 Mac", link=["数据线，或者", "加密的 Wi-Fi"],
               badge="胸牌", keys=["蓝牙", "键盘"], any="任意电脑", cloud="CLAUDE API", key=["填了自己的", "Key 才会用"],
               does=["Claude Code、Codex", "语音转文字、日程", "keybox hub"], shows=["AI 状态、日程", "验证码、密码", "遥控、小工具"], types=["自动输入验证码", "和快捷键"], asks=["给语音助手", "动脑子"]),
}


def wiring(lang):
    t, size = WIRING[lang], (1600, 440)
    im = Image.new("RGBA", size, INK + (255,))
    d = ImageDraw.Draw(im)

    def text(s, x, y, k, colour, bold=False):
        w = words(s, k, colour, bold=bold)
        w = w.crop(w.getbbox()[:1] + (0,) + w.getbbox()[2:3] + (w.height,))
        im.alpha_composite(w, (x - w.width // 2, y))

    def box(x, w, name, lines, colour, ink):
        d.rectangle((x - w // 2, 60, x + w // 2, 320), outline=colour, width=6, fill=colour if colour == RED else INK)
        text(name, x, 78, 3, ink, True)
        for i, s in enumerate(lines):
            text(s, x, 162 + i * 44, 2, ink)

    def arrow(x0, x1, y, colour, both=False):
        for x in range(x0 + 12, x1 - 12, 24):
            d.rectangle((x, y - 3, x + 11, y + 2), fill=colour)
        for i in range(4):
            d.rectangle((x1 - 6 - i * 6, y - 3 - i * 6, x1 - 1 - i * 6, y + 2 + i * 6), fill=colour)
            if both:
                d.rectangle((x0 + i * 6, y - 3 - i * 6, x0 + 5 + i * 6, y + 2 + i * 6), fill=colour)

    box(205, 290, t["cloud"], t["asks"], GREY, PAPER)
    box(640, 320, t["mac"], t["does"], PAPER, PAPER)
    box(1035, 250, t["badge"], t["shows"], RED, INK)
    box(1410, 260, t["any"], t["types"], GREY, PAPER)
    arrow(360, 470, 200, GREY, True)
    arrow(810, 900, 200, PAPER, True)
    arrow(1170, 1270, 200, PAPER)
    for x, lines in ((415, t["key"]), (855, t["link"]), (1220, t["keys"])):
        for i, s in enumerate(lines):
            text(s, x, 340 + i * 32, 2, GREY)
    im.putalpha(rounded(size, 36))
    return save(f"wiring.{lang}", [(im, 0)])


def icon(_):
    sys.path.insert(0, str(ROOT / "tools"))
    import gen_sprites as g
    drawing = g.shrink(g.cell(g.SHEETS / "sheets/husky.png", 0))[0:82, 22:104]
    colours = np.array([INK, PAPER, RED], np.uint8)
    im = Image.new("RGB", (100, 100), INK)
    im.paste(Image.fromarray(colours[drawing]), (9, 100 - drawing.shape[0]))
    im = big(im, 5).convert("RGBA")
    im.putalpha(rounded(im.size, 110))
    return save("icon", [(im, 0)])


JOBS = {"icon": [(icon, "")]}
for l in ("en", "zh"):
    JOBS[f"banner.{l}"] = [(banner, l)]
    JOBS[f"more.{l}"] = [(gallery, l)]
    JOBS[f"wiring.{l}"] = [(wiring, l)]
    for c in ("agents", "assistant", "today", "codes", "speed", "snake", "ssh", "guard", "sunrise"):
        JOBS[f"{c}.{l}"] = [(clip, l, c)]

if __name__ == "__main__":
    OUT.mkdir(exist_ok=True)
    picked = [j for n, js in JOBS.items() if not sys.argv[1:] or any(n.startswith(a) for a in sys.argv[1:]) for j in js]
    with ProcessPoolExecutor(8) as pool:
        for done in [pool.submit(*j) for j in picked]:
            print(done.result())
