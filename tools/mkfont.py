#!/usr/bin/env python3
"""Generate src/font_term.c: the terminal's monospace LVGL font.

Every glyph is a full 6x11 cell (4 bits per pixel), so text lines up on the
terminal grid. Letters come from DejaVu Sans Mono at 10 px; box drawing,
block elements and braille are drawn by hand so they meet their neighbours
exactly (fonts' versions are taller than a 11 px cell and would break up).

    python3 tools/mkfont.py                    # small: 6x11 cell, src/font_term.c
    python3 tools/mkfont.py --large            # large: 8x14 cell, src/font_term_large.c
    python3 tools/mkfont.py --font path/to/DejaVuSansMono.ttf
"""
import os
import sys
import unicodedata

from PIL import Image, ImageDraw, ImageFont

LARGE = "--large" in sys.argv
W, H = (8, 14) if LARGE else (6, 11)   # cell
BASE = 11 if LARGE else 8              # baseline row from the top (3 rows of descent below)
SIZE = 13 if LARGE else 10
NAME = "font_term_large" if LARGE else "font_term"
FONT = sys.argv[sys.argv.index("--font") + 1] if "--font" in sys.argv else "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", NAME + ".c")

RANGES = [
    (0x20, 0x7E),      # ASCII
    (0xA0, 0xFF),      # Latin-1
    (0x2022, 0x2022),  # bullet
    (0x2026, 0x2026),  # ellipsis
    (0x2190, 0x2193),  # arrows
    (0x2500, 0x259F),  # box drawing + blocks
    (0x25A0, 0x25FF),  # geometric shapes
    (0x2800, 0x28FF),  # braille (graphs in btop etc.)
]

font = ImageFont.truetype(FONT, SIZE)
asc, _ = font.getmetrics()


def text_glyph(cp):
    im = Image.new("L", (W + 4, H + 6), 0)
    d = ImageDraw.Draw(im)
    # draw so the font baseline lands on BASE (+3 for the canvas margin)
    d.text((0, 3 + BASE - asc), chr(cp), font=font, fill=255)
    return im.crop((0, 3, W, 3 + H))


CX, CY = W // 2 - 1, H // 2 - 1   # where lines meet in the cell


def box_glyph(cp):
    """Box drawing U+2500..257F from the Unicode name; None if not handled."""
    name = unicodedata.name(chr(cp), "")
    if not name.startswith("BOX DRAWINGS ") or "DASH" in name or "DIAGONAL" in name:
        return None
    body = name[len("BOX DRAWINGS "):].replace(" ARC", "")
    styles = ("LIGHT", "HEAVY", "DOUBLE", "SINGLE")
    glob = next((t for t in body.split() if t in styles), "LIGHT")
    seg = {}
    for part in body.split(" AND "):
        toks = part.split()
        st = next((t for t in toks if t in styles), None) or glob
        dirs = []
        for t in toks:
            if t == "VERTICAL": dirs += ["UP", "DOWN"]
            elif t == "HORIZONTAL": dirs += ["LEFT", "RIGHT"]
            elif t in ("UP", "DOWN", "LEFT", "RIGHT"): dirs.append(t)
        for dr in dirs:
            seg[dr] = "LIGHT" if st == "SINGLE" else st
    if not seg:
        return None
    im = Image.new("L", (W, H), 0)
    px = im.load()

    def hline(y, x0, x1):
        for x in range(max(0, x0), min(W - 1, x1) + 1): px[x, y] = 255

    def vline(x, y0, y1):
        for y in range(max(0, y0), min(H - 1, y1) + 1): px[x, y] = 255

    dbl_v = seg.get("UP") == "DOUBLE" or seg.get("DOWN") == "DOUBLE"
    dbl_h = seg.get("LEFT") == "DOUBLE" or seg.get("RIGHT") == "DOUBLE"
    for dr, st in seg.items():
        if dr in ("LEFT", "RIGHT"):
            xs = (0, CX + (1 if dbl_v else 0)) if dr == "LEFT" else (CX - (1 if dbl_v else 0), W - 1)
            rows = [CY - 1, CY + 1] if st == "DOUBLE" else [CY, CY + 1] if st == "HEAVY" else [CY]
            for y in rows: hline(y, *xs)
        else:
            ys = (0, CY + (1 if dbl_h else 0)) if dr == "UP" else (CY - (1 if dbl_h else 0), H - 1)
            cols = [CX - 1, CX + 1] if st == "DOUBLE" else [CX, CX + 1] if st == "HEAVY" else [CX]
            for x in cols: vline(x, *ys)
    return im


def block_glyph(cp):
    """Block elements U+2580..259F."""
    im = Image.new("L", (W, H), 0)
    d = ImageDraw.Draw(im)

    def rect(x0, y0, x1, y1, v=255):   # inclusive, fractional ends rounded
        d.rectangle((round(x0), round(y0), round(x1) - 1, round(y1) - 1), fill=v)

    o = cp - 0x2580
    if o == 0: rect(0, 0, W, H / 2)
    elif 1 <= o <= 8: rect(0, H - H * o / 8, W, H)
    elif 9 <= o <= 15: rect(0, 0, W * (16 - o) / 8, H)
    elif o == 16: rect(W / 2, 0, W, H)
    elif 17 <= o <= 19:
        v = (64, 128, 192)[o - 17]
        rect(0, 0, W, H, v)
    elif o == 20: rect(0, 0, W, H / 8)
    elif o == 21: rect(W - W / 8, 0, W, H)
    else:
        # quadrants 2596..259F: bits UL UR LL LR
        q = {0x16: "LL", 0x17: "LR", 0x18: "UL", 0x19: "UL LL LR", 0x1A: "UL LR",
             0x1B: "UL UR LL", 0x1C: "UL UR LR", 0x1D: "UR", 0x1E: "UR LL", 0x1F: "UR LL LR"}[o]
        for k in q.split():
            x0 = 0 if k[1] == "L" else W / 2
            y0 = 0 if k[0] == "U" else H / 2
            rect(x0, y0, x0 + W / 2, y0 + H / 2)
    return im


def braille_glyph(cp):
    bits = cp - 0x2800
    im = Image.new("L", (W, H), 0)
    px = im.load()
    # dots 1-8 -> (col, row); 2 columns x 4 rows
    pos = [(0, 0), (0, 1), (0, 2), (1, 0), (1, 1), (1, 2), (0, 3), (1, 3)]
    sx = W // 2
    for i, (c, r) in enumerate(pos):
        if bits & (1 << i):
            x, y = 1 + c * sx, 1 + round(r * (H - 3) / 3)   # 4 rows spread over the cell
            for dx in (0, 1):
                for dy in (0, 1):
                    if 0 <= x + dx < W and 0 <= y + dy < H: px[x + dx, y + dy] = 255
    return im


def glyph(cp):
    if 0x2500 <= cp <= 0x257F:
        g = box_glyph(cp)
        if g: return g
    if 0x2580 <= cp <= 0x259F:
        return block_glyph(cp)
    if 0x2800 <= cp <= 0x28FF:
        return braille_glyph(cp)
    return text_glyph(cp)


def pack4(im):
    """4 bpp, rows packed back to back (LVGL fmt_txt layout)."""
    vals = [v >> 4 for v in im.getdata()]
    if len(vals) % 2: vals.append(0)
    return bytes((vals[i] << 4) | vals[i + 1] for i in range(0, len(vals), 2))


bitmaps, dscs, cmaps = bytearray(), [], []
gid = 1
for a, b in RANGES:
    cmaps.append((a, b - a + 1, gid))
    for cp in range(a, b + 1):
        dscs.append((len(bitmaps), cp))
        bitmaps += pack4(glyph(cp))
        gid += 1

lines = ["/* Generated by tools/mkfont.py from DejaVu Sans Mono (Bitstream Vera"
         " licence); do not edit.", f" * {W}x{H} cell, 4 bpp, {gid - 1} glyphs. */",
         '#include "lvgl.h"', "",
         "static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {"]
for i in range(0, len(bitmaps), 24):
    lines.append("    " + ", ".join(f"0x{x:02x}" for x in bitmaps[i:i + 24]) + ",")
lines += ["};", "", "static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {",
          "    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0},"]
for off, cp in dscs:
    lines.append(f"    {{.bitmap_index = {off}, .adv_w = {W * 16}, .box_w = {W}, .box_h = {H},"
                 f" .ofs_x = 0, .ofs_y = {BASE - H}}}, /* U+{cp:04X} */")
lines += ["};", "", "static const lv_font_fmt_txt_cmap_t cmaps[] = {"]
for start, length, first in cmaps:
    lines.append(f"    {{.range_start = 0x{start:X}, .range_length = {length}, .glyph_id_start = {first},"
                 " .unicode_list = NULL, .glyph_id_ofs_list = NULL, .list_length = 0,"
                 " .type = LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY},")
lines += ["};", "",
          "static const lv_font_fmt_txt_dsc_t font_dsc = {",
          "    .glyph_bitmap = glyph_bitmap, .glyph_dsc = glyph_dsc, .cmaps = cmaps,",
          f"    .kern_dsc = NULL, .kern_scale = 0, .cmap_num = {len(cmaps)}, .bpp = 4,",
          "    .kern_classes = 0, .bitmap_format = 0,",
          "};", "",
          f"const lv_font_t {NAME} = {{",
          "    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,",
          "    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,",
          f"    .line_height = {H}, .base_line = {H - BASE},",
          "    .subpx = LV_FONT_SUBPX_NONE, .underline_position = -1, .underline_thickness = 1,",
          "    .dsc = &font_dsc, .fallback = NULL, .user_data = NULL,",
          "};", ""]
open(OUT, "w").write("\n".join(lines))
print(f"{OUT}: {gid - 1} glyphs, {len(bitmaps)} bytes of bitmaps")

# preview sheet for checking by eye
if os.environ.get("PREVIEW"):
    sheet = Image.new("L", (W * 64, H * ((gid + 63) // 64)), 0)
    for i, (off, cp) in enumerate(dscs):
        sheet.paste(glyph(cp), ((i % 64) * W, (i // 64) * H))
    sheet.resize((sheet.width * 3, sheet.height * 3), Image.NEAREST).save(os.environ["PREVIEW"])
