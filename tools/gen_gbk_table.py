#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
生成 include/gbk2uni.h —— GBK 双字节 -> Unicode 码位 的直查表

为什么要这张表：
  行情接口（腾讯/新浪/东财）返回的股票名是 GBK，而 LovyanGFX 的
  efontCN_16 按 Unicode 索引字形。在解析入口转一次 UTF-8，之后全链路
  都按 UTF-8 处理，屏上直接 drawString 即可。

覆盖范围：GBK 全集（首字节 0x81-0xFE，次字节 0x40-0xFE），
  126 x 191 = 24066 项，uint16 存储约 47KB，常量驻 Flash。

纯标准库，不依赖字体/网络，可随时重跑：
  python tools/gen_gbk_table.py
"""
import os

ROW0, ROWS = 0x81, 0xFE - 0x81 + 1      # 126
COL0, COLS = 0x40, 0xFE - 0x40 + 1      # 191

OUT = os.path.join(os.path.dirname(__file__), "..", "include", "gbk2uni.h")


def build():
    table = [[0] * COLS for _ in range(ROWS)]
    hit = 0
    for r in range(ROWS):
        b1 = ROW0 + r
        for c in range(COLS):
            b2 = COL0 + c
            if b2 == 0x7F:          # GBK 未使用 0x7F
                continue
            try:
                ch = bytes([b1, b2]).decode("gbk")
            except UnicodeDecodeError:
                continue
            if len(ch) != 1:
                continue
            cp = ord(ch)
            if cp > 0xFFFF:          # GBK 双字节不涉及增补平面
                continue
            table[r][c] = cp
            hit += 1
    return table, hit


def emit(table, hit):
    lines = []
    lines.append("#pragma once")
    lines.append("// ============================================================")
    lines.append("// GBK -> Unicode 直查表（由 tools/gen_gbk_table.py 生成，勿手改）")
    lines.append("//   索引: row = b1 - 0x%02X, col = b2 - 0x%02X" % (ROW0, COL0))
    lines.append("//   规模: %d x %d, 有效映射 %d 项, 约 %d KB" % (ROWS, COLS, hit, ROWS * COLS * 2 // 1024))
    lines.append("// ============================================================")
    lines.append("#include <stdint.h>")
    lines.append("")
    lines.append("#define GBK2UNI_ROW0 %d" % ROW0)
    lines.append("#define GBK2UNI_ROWS %d" % ROWS)
    lines.append("#define GBK2UNI_COL0 %d" % COL0)
    lines.append("#define GBK2UNI_COLS %d" % COLS)
    lines.append("")
    lines.append("static const uint16_t GBK2UNI[GBK2UNI_ROWS][GBK2UNI_COLS] = {")
    for r in range(ROWS):
        row = table[r]
        body = "".join("0x%04X," % v for v in row)
        # 每行 191 项，拆成两行便于阅读
        half = COLS // 2
        lines.append("  {" + body[:half * 7] + "")
        lines.append("   " + body[half * 7:] + "},")
    lines.append("};")
    lines.append("")
    return "\n".join(lines)


def main():
    table, hit = build()
    txt = emit(table, hit)

    dst = os.path.abspath(OUT)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    with open(dst, "w", encoding="utf-8", newline="\n") as f:
        f.write(txt)

    # 自检：几个必须对得上的字
    probes = {"中": 0x4E2D, "股": 0x80A1, "票": 0x7968, "科": 0x79D1, "曙": 0x66D9}
    for ch, want in probes.items():
        b = ch.encode("gbk")
        got = table[b[0] - ROW0][b[1] - COL0]
        assert got == want, "%s: 0x%04X != 0x%04X" % (ch, got, want)

    print("已写 %s" % dst)
    print("有效映射 %d / %d 项，约 %d KB" % (hit, ROWS * COLS, ROWS * COLS * 2 // 1024))
    print("自检通过：中股股票科曙")


if __name__ == "__main__":
    main()
