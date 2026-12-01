#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
从 stock_prospect.py 的 THEME_KEYWORDS 生成 include/theme_kw.h

直接 import 原文件取常量，不手抄——130 多条关键词手抄必错，
而且以后 PC 版改了词典，重跑这个脚本就同步了。

  python tools/gen_theme.py
"""
import importlib.util
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))       # stock_prospect/
OUT = os.path.join(HERE, "..", "include", "theme_kw.h")


def load_model():
    src = os.path.join(ROOT, "stock_prospect.py")
    if not os.path.exists(src):
        sys.exit("找不到 %s" % src)
    spec = importlib.util.spec_from_file_location("sp_model", src)
    mod = importlib.util.module_from_spec(spec)
    sys.dont_write_bytecode = True
    spec.loader.exec_module(mod)
    return mod


def main():
    mod = load_model()
    kws = mod.THEME_KEYWORDS

    # UTF-8 字面量：源码本来就是 UTF-8，直接写，不用转义
    for kw, _ in kws:
        assert '"' not in kw and "\\" not in kw, kw

    lines = []
    lines.append("#pragma once")
    lines.append("// ============================================================")
    lines.append("// 赛道景气词典 —— 由 tools/gen_theme.py 从 stock_prospect.py 生成")
    lines.append("//   共 %d 条，UTF-8 字面量，与 PC 版逐条一致" % len(kws))
    lines.append("//   命中行业板块 +3 分，命中概念 +0 分（与 Python 的 elif 行为一致）")
    lines.append("// ============================================================")
    lines.append("#include <stdint.h>")
    lines.append("")
    lines.append("struct ThemeKw { const char *kw; uint8_t score; };")
    lines.append("")
    lines.append("static const ThemeKw THEME_KW[] = {")
    for kw, sc in kws:
        lines.append('    {"%s", %d},' % (kw, sc))
    lines.append("};")
    lines.append("")
    lines.append("#define THEME_KW_N %d" % len(kws))
    lines.append("")

    dst = os.path.abspath(OUT)
    with open(dst, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))
    print("已写 %s（%d 条关键词）" % (dst, len(kws)))


if __name__ == "__main__":
    main()
