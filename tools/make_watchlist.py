#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 data/watchlist.txt 生成 include/watchlist.h

用法: python tools/make_watchlist.py
"""
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "data", "watchlist.txt")
DST = os.path.join(ROOT, "include", "watchlist.h")


def main():
    lines = open(SRC, encoding="utf-8", errors="replace").read().splitlines()
    items = []
    for ln in lines:
        ln = ln.strip()
        if not ln or ln.startswith("#"):
            continue
        m = re.search(r"([a-z]{2})?(\d{6})", ln, re.I)
        if not m:
            continue
        pfx, code = m.group(1), m.group(2)
        if not pfx:
            pfx = "sh" if code[0] == "6" else ("sz" if code[0] in "03" else "bj")
        sym = (pfx + code).lower()
        if sym not in items:
            items.append(sym)

    with open(DST, "w", encoding="utf-8") as f:
        f.write("#pragma once\n")
        f.write("// ============================================================\n")
        f.write("// 标的池 —— 由 data/watchlist.txt 生成，勿手改\n")
        f.write("// 重新生成: python tools/make_watchlist.py\n")
        f.write("// ============================================================\n")
        f.write("#define WATCH_N %d\n\n" % len(items))
        f.write("static const char *WATCH[WATCH_N] = {\n")
        for s in items:
            f.write('    "%s",\n' % s)
        f.write("};\n")
    print("已写 %s，共 %d 只" % (DST, len(items)))


if __name__ == "__main__":
    main()
