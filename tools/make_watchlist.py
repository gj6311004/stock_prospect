#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 data/watchlist.txt 生成 include/watchlist.h（内置默认表）

用法: python tools/make_watchlist.py

为什么还要这张表：
  运行时的标的池存在 LittleFS 的 /watchlist.txt 里（网页可增删），
  但首次开机、或者文件被误删/写坏时，总得有个起点。
  这张表就是那个起点——只在文件不存在时用来初始化一次。

名字一起写进去：
  以前只存代码，因为反正快照会回填名字。但网页端"添加"要立刻在列表里
  看到名字，而且用户可能先加股票后联网，所以默认表带上名字更省事。
"""
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "data", "watchlist.txt")
DST = os.path.join(ROOT, "include", "watchlist.h")


def cstr(s):
    """C 字符串字面量转义（名字里基本只有中文，保险起见还是转一下）"""
    out = []
    for ch in s:
        if ch == '"':
            out.append('\\"')
        elif ch == "\\":
            out.append("\\\\")
        elif ch == "\t":
            out.append("\\t")
        else:
            out.append(ch)
    return "".join(out)


def main():
    lines = open(SRC, encoding="utf-8", errors="replace").read().splitlines()
    items = []
    seen = set()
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

        # 指数不进标的池：没有财务报表，混进来还会把 PE/PB 分位推偏
        # （航发动力就是这么被挤过 80% 那条线的）
        if sym.startswith("sh000") or sym.startswith("sz399"):
            continue
        if sym in seen:
            continue

        name = ln[: m.start()].strip() or code
        seen.add(sym)
        items.append((sym, name))

    with open(DST, "w", encoding="utf-8") as f:
        f.write("#pragma once\n")
        f.write("// ============================================================\n")
        f.write("// 内置默认标的池 —— 由 data/watchlist.txt 生成，勿手改\n")
        f.write("// 重新生成: python tools/make_watchlist.py\n")
        f.write("//\n")
        f.write("// 运行时以 LittleFS 的 /watchlist.txt 为准（网页可增删），\n")
        f.write("// 这张表只在那个文件不存在时用来初始化一次。\n")
        f.write("// ============================================================\n")
        f.write("#define WATCH_DEFAULT_N %d\n\n" % len(items))
        f.write("static const char *WATCH_DEFAULT_SYM[WATCH_DEFAULT_N] = {\n")
        for sym, _ in items:
            f.write('    "%s",\n' % sym)
        f.write("};\n\n")
        f.write("static const char *WATCH_DEFAULT_NAME[WATCH_DEFAULT_N] = {\n")
        for _, name in items:
            f.write('    "%s",\n' % cstr(name))
        f.write("};\n")
    print("已写 %s，共 %d 只" % (DST, len(items)))


if __name__ == "__main__":
    main()
