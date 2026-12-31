#!/usr/bin/env python3
"""Puts the pixel font into index.html, with only the characters the page uses. Run it after changing the text:
python3 docs/explainer/font.py fusion-pixel-12px-proportional-zh_hans.ttf      (needs fonttools and brotli)"""
import base64, io, re, sys
from pathlib import Path
from fontTools import subset
from fontTools.ttLib import TTFont

page = Path(__file__).with_name("index.html")
html = page.read_text()
font = TTFont(sys.argv[1])
rest = re.sub(r"base64,[^)]*\)", "", html)
cutter = subset.Subsetter(subset.Options(flavor="woff2", layout_features=["kern"]))
cutter.populate(text="".join(map(chr, range(32, 127))) + rest)
cutter.subset(font)
font.flavor = "woff2"
out = io.BytesIO()
font.save(out)
page.write_text(re.sub(r"base64,[^)]*\)", lambda _: f"base64,{base64.b64encode(out.getvalue()).decode()})", html))
print(len(out.getvalue()), "bytes")
