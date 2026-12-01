# -*- coding: utf-8 -*-
"""交叉验证：把 C++ 端（kline.h + scoring.h）的算法在 Python 里逐行复刻，
与 stock_prospect.py 原版对比，确认打分一致。

数据源统一用新浪 K 线（即固件 M1 的主源），保证两边输入相同。
"""
import json
import math
import os
import ssl
import sys
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))   # atkb-box-stock 工程根
sys.path.insert(0, os.path.dirname(ROOT))                            # 上一级放 stock_prospect.py
import stock_prospect as sp

UA = ("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
      "(KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36")
CTX = ssl.create_default_context()
CTX.check_hostname = False
CTX.verify_mode = ssl.CERT_NONE


def http_get(url, referer):
    req = urllib.request.Request(url, headers={
        "User-Agent": UA, "Referer": referer,
        "Accept-Encoding": "identity"})
    with urllib.request.urlopen(req, timeout=15, context=CTX) as r:
        return r.read().decode("utf-8", "replace")


def sina_bars(sym):
    url = ("http://money.finance.sina.com.cn/quotes_service/api/json_v2.php/"
           "CN_MarketData.getKLineData?symbol=%s&scale=240&ma=no&datalen=320" % sym)
    raw = http_get(url, "https://finance.sina.com.cn/")
    arr = json.loads(raw)
    out = []
    for r in arr:
        c = float(r["close"])
        if c > 0:
            out.append({"date": r["day"][:10], "open": float(r["open"]),
                        "close": c, "high": float(r["high"]),
                        "low": float(r["low"]), "vol": float(r["volume"])})
    return out


# ---------------- C++ 侧算法复刻（严格照 include/kline.h + scoring.h） ----------------
def cpp_stats(bars):
    n = len(bars)
    st = {"px": float("nan"), "ma20": float("nan"), "ma60": float("nan"),
          "ma120": float("nan"), "ret60": float("nan"), "ytd": float("nan"),
          "dd": float("nan"), "n": n}
    if n < 20:
        return st
    close = [b["close"] for b in bars]
    year = [int(b["date"][:4]) - 2000 for b in bars]
    px = close[-1]
    st["px"] = px

    def ma(k):
        if n < k:
            return float("nan")
        return sum(close[n - k:]) / float(k)

    st["ma20"], st["ma60"], st["ma120"] = ma(20), ma(60), ma(120)
    if n > 60:
        base = close[n - 1 - 60]
        if base > 0:
            st["ret60"] = (px / base - 1.0) * 100.0

    last_yr = year[-1]
    base_idx = -1
    for i in range(n - 1, -1, -1):
        if year[i] != last_yr:
            base_idx = i
            break
    if base_idx >= 0 and close[base_idx] > 0:
        st["ytd"] = (px / close[base_idx] - 1.0) * 100.0

    w = min(n, 250)
    hi = max(close[n - w:])
    if hi > 0:
        st["dd"] = (px / hi - 1.0) * 100.0
    return st


def cpp_lerp(x, pts):
    if x is None or (isinstance(x, float) and math.isnan(x)):
        return float("nan")
    if x <= pts[0][0]:
        return float(pts[0][1])
    if x >= pts[-1][0]:
        return float(pts[-1][1])
    for (x0, y0), (x1, y1) in zip(pts, pts[1:]):
        if x0 <= x <= x1:
            t = (x - x0) / (x1 - x0)
            return y0 + t * (y1 - y0)
    return float(pts[-1][1])


def cpp_wavg(parts, wts):
    tot = tw = 0.0
    for s, w in zip(parts, wts):
        if math.isnan(s) or w <= 0:
            continue
        tot += s * w
        tw += w
    return float("nan") if tw == 0 else tot / tw


def cpp_momentum(st, rel60):
    hits = 0
    if not math.isnan(st["ma20"]) and st["px"] > st["ma20"]:
        hits += 1
    if not math.isnan(st["ma60"]) and st["px"] > st["ma60"]:
        hits += 1
    if not math.isnan(st["ma120"]) and st["px"] > st["ma120"]:
        hits += 1
    s_ma = [20.0, 42.0, 68.0, 88.0][hits]
    if hits == 3 and not math.isnan(st["ma20"]) and not math.isnan(st["ma60"]) \
            and st["ma20"] > st["ma60"]:
        s_ma = 94.0

    R60 = [(-40, 5), (-25, 20), (-10, 38), (0, 50), (10, 62), (25, 78), (50, 90), (100, 97)]
    YTD = [(-40, 5), (-20, 22), (-5, 40), (0, 50), (10, 62), (25, 78), (50, 90), (120, 97)]
    DD = [(-70, 15), (-50, 35), (-35, 52), (-25, 66), (-15, 80), (-8, 90), (-3, 95)]

    s_r60 = cpp_lerp(st["ret60"], R60)
    s_ytd = cpp_lerp(st["ytd"], YTD)
    s_dd = cpp_lerp(st["dd"], DD)
    score = cpp_wavg([s_ma, s_r60, s_ytd, s_dd], [0.30, 0.25, 0.25, 0.20])

    if not math.isnan(score) and not math.isnan(rel60):
        if rel60 > 20:
            score += 4
        elif rel60 > 8:
            score += 2
        elif rel60 < -20:
            score -= 4
        elif rel60 < -8:
            score -= 2
        score = max(0.0, min(100.0, score))
    return score


# ---------------- 对比 ----------------
def main():
    import re
    import time

    wl = os.path.join(ROOT, "data", "watchlist.txt")
    syms = []
    if os.path.exists(wl):
        for ln in open(wl, encoding="utf-8"):
            m = re.search(r"([a-z]{2})?(\d{6})", ln, re.I)
            if m:
                pfx, code = m.group(1), m.group(2)
                if not pfx:
                    pfx = "sh" if code[0] == "6" else ("sz" if code[0] in "03" else "bj")
                syms.append((pfx + code).lower())
    if not syms:
        syms = ["sh603019", "sz002230", "sh688256", "sz002594", "sh601127"]

    bench = cpp_stats(sina_bars("sh000300"))
    bench_ret60 = bench["ret60"]
    print("基准 sh000300 近60日: %.2f%%  |  标的数 %d" % (bench_ret60, len(syms)))
    print()
    print("%-10s %8s %8s %8s %5s %10s %10s" %
          ("symbol", "ret60", "ytd", "dd", "hit", "py_score", "cpp_score"))

    t0 = time.time()
    worst = 0.0
    scored = []
    for sym in syms:
        try:
            bars = sina_bars(sym)
        except Exception as e:
            print("%-10s 抓取失败 %r" % (sym, e))
            continue
        if len(bars) < 60:
            print("%-10s 数据不足 %d" % (sym, len(bars)))
            continue
        st = cpp_stats(bars)

        py_st = sp.kline_stats(bars)
        py_rel = None
        if py_st.get("ret60") is not None and bench_ret60 is not None:
            py_rel = py_st["ret60"] - bench_ret60
        py_score, _ = sp.score_momentum({
            "px": py_st.get("px"), "ret60": py_st.get("ret60"),
            "ytd": sp.ytd_return(bars), "dd": py_st.get("dd"), "rel60": py_rel,
            "ma20": py_st.get("ma20"), "ma60": py_st.get("ma60"),
            "ma120": py_st.get("ma120")})

        rel = st["ret60"] - bench_ret60 if not math.isnan(st["ret60"]) else float("nan")
        cpp_score = cpp_momentum(st, rel)

        diff = abs(py_score - cpp_score)
        worst = max(worst, diff)
        hits = sum(1 for k in ("ma20", "ma60", "ma120")
                   if not math.isnan(st[k]) and st["px"] > st[k])
        scored.append((cpp_score, sym))
        flag = "" if diff < 0.01 else "  <== 不一致"
        print("%-10s %8.2f %8.2f %8.2f %5d %10.2f %10.2f%s"
              % (sym, st["ret60"], st["ytd"], st["dd"], hits,
                 py_score, cpp_score, flag))

    print()
    print("总耗时 %.1fs（%d 只，串行 HTTP）" % (time.time() - t0, len(syms)))
    print("最大分差: %.4f  ->  %s" % (worst, "一致" if worst < 0.01 else "存在偏差"))
    scored.sort(reverse=True)
    print("\n前 8 名（屏幕首页）:")
    for s, sym in scored[:8]:
        print("   %-10s %5.1f" % (sym, s))
    vals = [s for s, _ in scored]
    if vals:
        print("\n分布: min %.1f  p25 %.1f  中位 %.1f  p75 %.1f  max %.1f"
              % (min(vals), sorted(vals)[len(vals)//4], sorted(vals)[len(vals)//2],
                 sorted(vals)[len(vals)*3//4], max(vals)))


if __name__ == "__main__":
    main()
