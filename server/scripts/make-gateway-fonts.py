"""Convert the ink-gateway pixel-font TTFs to BDF at their native pixel size.

The gateway's 4 canvas fonts are pixel fonts (native 12px, WenQuanYi 16px). Two of them
are already bundled with inkboard (fusion-pixel-12px and wqy-bitmapsong-16px); this script
rasterises the other two (Z工坊像素黑体 zpix, 目哉像素 muzai) from their TTF sources into
`assets/fonts/gateway-*.bdf.gz` using Pillow + fontTools (same 50% threshold as make-fonts.py).

Usage:
  python scripts/make-gateway-fonts.py <Z工坊像素黑体CN.ttf> <目哉像素.ttf>
"""
import gzip
import os
import sys

from fontTools.ttLib import TTFont
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.join(os.path.dirname(__file__), "..")
OUT = os.path.join(ROOT, "assets", "fonts")


def charset():
    out = set(range(0x20, 0x7F))  # ASCII
    out |= {ord(c) for c in "，。、；：？！“”‘’（）《》【】「」『』…—–·％＋－／～ ・°℃"}
    # Every GB2312 code point.
    for b1 in range(0xA1, 0xF8):
        for b2 in range(0xA1, 0xFF):
            try:
                ch = bytes([b1, b2]).decode("gb2312")
            except UnicodeDecodeError:
                continue
            if len(ch) == 1:
                out.add(ord(ch))
    return out


def ttf_to_bdf(src, px, keep, name):
    font = ImageFont.truetype(src, size=px, layout_engine=ImageFont.Layout.BASIC)
    cmap = TTFont(src, lazy=True).getBestCmap()
    ascent, descent = font.getmetrics()
    pad = px
    glyphs = []
    for cp in sorted(keep):
        ch = chr(cp)
        if cp not in cmap:
            continue
        adv = round(font.getlength(ch))
        img = Image.new("L", (adv + 2 * pad, ascent + descent + 2 * pad), 0)
        ImageDraw.Draw(img).text((pad, pad + ascent), ch, font=font, fill=255, anchor="ls")
        bw = img.point(lambda v: 255 if v >= 128 else 0)
        box = bw.getbbox()
        if box is None:
            glyphs.append((cp, adv, 0, 0, 0, 0, []))
            continue
        left, top, right, bottom = box
        w, h = right - left, bottom - top
        data = bw.crop(box).tobytes()
        rows = []
        for yy in range(h):
            v = 0
            for xx in range(w):
                v = (v << 1) | (1 if data[yy * w + xx] else 0)
            rows.append(v << ((w + 7) // 8 * 8 - w))
        glyphs.append((cp, adv, w, h, left - pad, (pad + ascent) - bottom, rows))
    write_bdf(name, px, ascent, descent, glyphs)


def write_bdf(name, px, ascent, descent, glyphs):
    parts = [f"STARTFONT 2.1\nFONT {name}\nSIZE {px} 75 75\nFONTBOUNDINGBOX {px * 2} {ascent + descent} 0 {-descent}\n",
             f"STARTPROPERTIES 3\nPIXEL_SIZE {px}\nFONT_ASCENT {ascent}\nFONT_DESCENT {descent}\nENDPROPERTIES\n",
             f"CHARS {len(glyphs)}\n"]
    for cp, adv, w, h, xo, yo, rows in glyphs:
        parts.append(f"STARTCHAR U+{cp:04X}\nENCODING {cp}\nSWIDTH 500 0\nDWIDTH {adv} 0\nBBX {w} {h} {xo} {yo}\nBITMAP\n")
        parts.extend(f"{r:0{(w + 7) // 8 * 2}X}\n" for r in rows)
        parts.append("ENDCHAR\n")
    parts.append("ENDFONT\n")
    dst = os.path.join(OUT, f"{name}.bdf.gz")
    with gzip.open(dst, "wt", encoding="ascii", newline="\n", compresslevel=9) as f:
        f.write("".join(parts))
    print(f"{os.path.basename(dst)}: {len(glyphs)} glyphs, {os.path.getsize(dst) // 1024} KB")


if __name__ == "__main__":
    if len(sys.argv) < 3:
        print("usage: python make-gateway-fonts.py <zpix.ttf> <muzai.ttf>")
        sys.exit(1)
    keep = charset()
    ttf_to_bdf(sys.argv[1], 12, keep, "gateway-zpix-12px")
    ttf_to_bdf(sys.argv[2], 12, keep, "gateway-muzai-12px")
    print(f"charset: {len(keep)} code points")
