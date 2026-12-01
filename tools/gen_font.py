#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成完整 GB2312 汉字点阵字库（12x12, 按 GBK 码升序 + 二分查找）

覆盖 GB2312 汉字区全部 6763 字，股票名/行业名/概念名都不会缺字。
产物约 170KB，直接编译进固件（Flash 16MB 不在意，且不占 RAM）。

用法:
    python tools/gen_font.py \
        --font /usr/share/fonts/truetype/wqy/wqy-zenhei.ttc \
        --out  include/gb2312_glyphs.h
"""
import argparse
import glob
import os
import sys

SIZE = 12          # 字模边长
THRESHOLD = 96     # 二值化阈值


def find_font(explicit):
    cands = []
    if explicit:
        cands.append(explicit)
    for pat in (
        "/usr/share/fonts/**/wqy-zenhei*.tt*",
        "/usr/share/fonts/**/wqy-microhei*.tt*",
        "/usr/share/fonts/**/*CJK*.tt*",
        "/usr/share/fonts/**/*cjk*.tt*",
    ):
        cands += glob.glob(pat, recursive=True)
    for c in cands:
        if os.path.exists(c):
            return c
    return None


def gb2312_chars():
    """按 GBK 码升序枚举 GB2312 汉字区全部字符"""
    out = []
    for b1 in range(0xB0, 0xF8):
        for b2 in range(0xA1, 0xFF):
            try:
                ch = bytes([b1, b2]).decode("gb2312")
            except UnicodeDecodeError:
                continue
            out.append(((b1 << 8) | b2, ch))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--font", default=None)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    try:
        from PIL import Image, ImageDraw, ImageFont
    except ImportError:
        sys.exit("需要 pillow: pip install pillow")

    font_path = find_font(args.font)
    if not font_path:
        sys.exit("找不到中文字体，请用 --font 指定")
    print("字体:", font_path)

    font = ImageFont.truetype(font_path, SIZE)
    chars = gb2312_chars()
    print("候选字符:", len(chars))

    glyphs = []
    blank = 0
    for gbk, ch in chars:
        canvas = Image.new("L", (SIZE + 8, SIZE + 8), 0)
        d = ImageDraw.Draw(canvas)
        bbox = d.textbbox((0, 0), ch, font=font)
        w = bbox[2] - bbox[0]
        h = bbox[3] - bbox[1]
        dx = (SIZE - w) // 2 - bbox[0]
        dy = (SIZE - h) // 2 - bbox[1]
        d.text((dx, dy), ch, font=font, fill=255)

        rows = []
        for y in range(SIZE):
            v = 0
            for x in range(SIZE):
                if canvas.getpixel((x, y)) >= THRESHOLD:
                    v |= 1 << (15 - x)      # 高 12 位有效
            rows.append(v)
        if not any(rows):
            blank += 1
            rows = [0] * SIZE
        glyphs.append((gbk, rows))

    glyphs.sort(key=lambda kv: kv[0])
    print("生成字形:", len(glyphs), "空白:", blank)

    os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        f.write("// 自动生成 —— 勿手改。源码: tools/gen_font.py\n")
        f.write("// GB2312 汉字区 %d 字，%dx%d 点阵，每行 1 个 uint16（高 %d 位有效）\n"
                % (len(glyphs), SIZE, SIZE, SIZE))
        f.write("#pragma once\n#include <stdint.h>\n\n")
        f.write("#define GLYPH_W %d\n#define GLYPH_H %d\n" % (SIZE, SIZE))
        f.write("#define GLYPH_N %d\n\n" % len(glyphs))

        f.write("static const uint16_t GLYPH_CODE[GLYPH_N] = {\n")
        for i in range(0, len(glyphs), 12):
            f.write("    " + ",".join("0x%04X" % g for g, _ in glyphs[i:i + 12]) + ",\n")
        f.write("};\n\n")

        f.write("static const uint16_t GLYPH_ROWS[GLYPH_N][GLYPH_H] = {\n")
        for gbk, rows in glyphs:
            uni = ord(bytes([gbk >> 8, gbk & 0xFF]).decode("gb2312"))
            f.write("    {" + ",".join("0x%04X" % r for r in rows) + "}, // %04X\n" % uni)
        f.write("};\n")

    print("已写:", args.out, os.path.getsize(args.out), "bytes")


if __name__ == "__main__":
    main()
