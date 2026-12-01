# -*- coding: utf-8 -*-
"""
六维打分一致性验证：把 C++（score6.h / em_fin.h）的算法在 Python 里逐行复刻，
与 PC 版 stock_prospect.py 的 analyse() 对同一份数据比分数。

注意：这里验证的是**算法口径**（公式、权重、缺失处理、兜底顺序），
不是 C++ 代码本身。口径一致后再靠固件上屏数字做最终确认。

  python tools/verify_six.py [只数]
"""
import json
import math
import os
import re
import sys
import urllib.parse
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, ROOT)
sys.dont_write_bytecode = True

import stock_prospect as sp                                  # noqa: E402

EM = "http://datacenter-web.eastmoney.com/api/data/v1/get"
HDR = {"User-Agent": "Mozilla/5.0", "Referer": "https://data.eastmoney.com/"}

FIN_COLS = ("SECUCODE,REPORT_DATE,TOTALOPERATEREVETZ,PARENTNETPROFITTZ,XSMLL,"
            "XSJLL,ZCFZL,LD,EPSJB,MGJYXJJE,ROEJQ,TOTALOPERATEREVE,PARENTNETPROFIT")
PRED_COLS = ("SECURITY_CODE,INDUSTRY_BOARD,CONCEPTINDEX_BOARD,EPS1,EPS2,EPS3,EPS4,"
             "YEAR1,YEAR2,YEAR3,YEAR4,DEC_AIMPRICEMAX,RATING_ORG_NUM")
VAL_COLS = "SECURITY_CODE,PEG_CAR,PE_TTM,PB_MRQ,BOARD_NAME,TRADE_DATE"


def em(report, cols, filt, size, sort_col=None):
    # 排序列名各表不同：财务表 REPORT_DATE，估值表只有 TRADE_DATE，
    # 传错会返回"REPORT_DATE排序列不存在"，PEG 会一直取不到
    qs = ("reportName=%s&columns=%s&filter=%s&pageNumber=1&pageSize=%d"
          % (report, cols, urllib.parse.quote(filt, safe=""), size))
    if sort_col:
        qs += "&sortColumns=%s&sortTypes=-1" % sort_col
    qs += "&source=WEB&client=WEB"
    raw = urllib.request.urlopen(urllib.request.Request(EM + "?" + qs, headers=HDR),
                                 timeout=25).read()
    return (json.loads(raw.decode()) or {}).get("result") or {}


def cagr(yr, vals, years):
    """与 em_fin.h cagrOf 逐行一致"""
    n = len(vals)
    if n < 2:
        return None
    li = n - 1
    bi = n - 1 - years if n >= years + 1 else 0
    lv, bv = vals[li], vals[bi]
    if not (bv > 0) or not (lv > 0):
        return None
    span = max(1, int(yr[li]) - int(yr[bi]))
    g = ((lv / bv) ** (1.0 / span) - 1) * 100
    if not math.isfinite(g):
        return None
    return max(-99.0, min(300.0, g))


def build_metrics(code, market, pe, pb):
    """复刻 em_fin.h：三次请求 + 字段映射 + 兜底顺序"""
    secu = "%s.%s" % (code, market)
    m = {"pe_ttm": pe, "pb": pb, "pe_pct": None, "pb_pct": None}
    m.update({"rev_yoy": None, "np_yoy": None, "gross_margin": None, "net_margin": None,
              "debt_ratio": None, "current_ratio": None, "cash_ratio": None,
              "roe": None, "rev_cagr3": None, "np_cagr3": None, "fcst_growth": None,
              "peg": None, "industry": "", "concepts": ""})

    fin = em("RPT_F10_FINANCE_MAINFINADATA", FIN_COLS,
             '(SECUCODE="%s")' % secu, 20, "REPORT_DATE").get("data") or []
    yr, rev, npf, roeA = [], [], [], []
    for i, row in enumerate(fin):
        d = str(row.get("REPORT_DATE") or "")
        if i == 0:
            m["rev_yoy"] = sp.num(row.get("TOTALOPERATEREVETZ"))
            m["np_yoy"] = sp.num(row.get("PARENTNETPROFITTZ"))
            m["gross_margin"] = sp.num(row.get("XSMLL"))
            m["net_margin"] = sp.num(row.get("XSJLL"))
            m["debt_ratio"] = sp.num(row.get("ZCFZL"))
            m["current_ratio"] = sp.num(row.get("LD"))
            eps = sp.num(row.get("EPSJB"))
            ocf = sp.num(row.get("MGJYXJJE"))
            if eps is not None and eps > 0 and ocf is not None:
                m["cash_ratio"] = ocf / eps
            roe0 = sp.num(row.get("ROEJQ"))
            if roe0 is not None:
                mm = 12
                if len(d) >= 7:
                    mo = int(d[5:7])
                    if mo in (3, 6, 9):
                        mm = mo
                m["roe"] = roe0 * 12.0 / mm if mm < 12 else roe0
        if len(d) >= 10 and d[5:10] == "12-31":
            yr.append(int(d[:4]))
            rev.append(sp.num(row.get("TOTALOPERATEREVE")))
            npf.append(sp.num(row.get("PARENTNETPROFIT")))
            roeA.append(sp.num(row.get("ROEJQ")))

    # 反转为升序
    yr, rev, npf, roeA = yr[::-1], rev[::-1], npf[::-1], roeA[::-1]

    yrV, revV = [], []
    yrN, npV = [], []
    for i in range(len(yr)):
        if rev[i] is not None:
            yrV.append(yr[i]); revV.append(rev[i])
        if npf[i] is not None:
            yrN.append(yr[i]); npV.append(npf[i])
    m["rev_cagr3"] = cagr(yrV, revV, 3)
    m["np_cagr3"] = cagr(yrN, npV, 3)

    for i in range(len(roeA) - 1, -1, -1):
        if roeA[i] is not None:
            m["roe"] = roeA[i]
            break

    pred = (em("RPT_WEB_RESPREDICT", PRED_COLS,
               '(SECURITY_CODE="%s")' % code, 1, None).get("data") or [{}])[0]
    m["industry"] = pred.get("INDUSTRY_BOARD") or ""
    m["concepts"] = pred.get("CONCEPTINDEX_BOARD") or ""
    e1, e2 = sp.num(pred.get("EPS1")), sp.num(pred.get("EPS2"))
    if e1 is not None and e1 > 0 and e2 is not None and e2 > 0:
        m["fcst_growth"] = (e2 / e1 - 1) * 100

    val = (em("RPT_VALUEANALYSIS_DET", VAL_COLS,
              '(SECURITY_CODE="%s")' % code, 1, "TRADE_DATE").get("data") or [{}])[0]
    peg_car = sp.num(val.get("PEG_CAR"))
    if m["pe_ttm"] is None:
        m["pe_ttm"] = sp.num(val.get("PE_TTM"))
    if m["pb"] is None:
        m["pb"] = sp.num(val.get("PB_MRQ"))
    if not m["industry"]:
        m["industry"] = val.get("BOARD_NAME") or ""

    if peg_car is not None and peg_car > 0:
        m["peg"] = peg_car
    elif m["pe_ttm"] is not None and m["pe_ttm"] > 0:
        if m["fcst_growth"] is not None and m["fcst_growth"] > 1:
            m["peg"] = m["pe_ttm"] / m["fcst_growth"]
        elif m["np_cagr3"] is not None and m["np_cagr3"] > 1:
            m["peg"] = m["pe_ttm"] / m["np_cagr3"]
    return m


def main():
    limit = int(sys.argv[1]) if len(sys.argv) > 1 else 12

    wl = os.path.join(HERE, "..", "data", "watchlist.txt")
    syms = [s.strip().lower() for s in open(wl, encoding="utf-8").read().split()
            if re.fullmatch(r"(sh|sz|bj)\d{6}", s.strip().lower())]
    recs = []
    for s in syms:
        recs.append({"symbol": s, "code": s[2:],
                     "market": "1" if s[:2] == "sh" else "0",
                     "name": "", "index": False})

    cache = os.path.join(ROOT, ".cache")
    os.makedirs(cache, exist_ok=True)
    # refresh=True 强制丢弃本地缓存，避免和实时请求的数据版本不一致
    cli = sp.HttpClient(cache, refresh=True)
    quotes = sp.fetch_quotes(cli, [r["symbol"] for r in recs])
    bench = sp.kline_stats(sp.fetch_kline(cli, "sh000300", 320)).get("ret60")

    pe_vals = {r["code"]: (quotes.get(r["symbol"]) or {}).get("pe_ttm") for r in recs}
    pb_vals = {r["code"]: (quotes.get(r["symbol"]) or {}).get("pb") for r in recs}
    peers = {"quotes": quotes, "pe_pct": sp.pctile_map(pe_vals),
             "pb_pct": sp.pctile_map(pb_vals), "with_fin": True}

    print("%-9s %7s %7s %7s %7s %7s %7s | %8s %8s %7s"
          % ("code", "growth", "profit", "quality", "value", "momentum", "theme",
             "py_total", "cpp_total", "diff"))

    worst = 0.0
    for r in recs[:limit]:
        py = sp.analyse(cli, r, bench, peers)
        q = quotes.get(r["symbol"]) or {}
        m = build_metrics(r["code"], "SH" if r["market"] == "1" else "SZ",
                          (q.get("pe_ttm") if q.get("pe_ttm") else None),
                          (q.get("pb") if q.get("pb") else None))
        m["pe_pct"] = peers["pe_pct"].get(r["code"])
        m["pb_pct"] = peers["pb_pct"].get(r["code"])

        mm = dict(m)
        mm["px"] = py.get("px")
        mm["ma20"], mm["ma60"], mm["ma120"] = py.get("ma20"), py.get("ma60"), py.get("ma120")
        mm["ret60"], mm["ytd"], mm["dd"] = py.get("ret60"), py.get("ytd"), py.get("dd")
        mm["rel60"] = py.get("rel60")

        sg, _ = sp.score_growth(m)
        spf, _ = sp.score_profit(m)
        sq, _ = sp.score_quality(m)
        sv, _ = sp.score_valuation(m)
        st, _ = sp.score_theme({"industry": m["industry"], "concepts": m["concepts"]})
        sm, _ = sp.score_momentum(mm)

        total = sp.wavg([(sg, sp.WEIGHTS["growth"]), (spf, sp.WEIGHTS["profit"]),
                         (sq, sp.WEIGHTS["quality"]), (sv, sp.WEIGHTS["valuation"]),
                         (sm, sp.WEIGHTS["momentum"]), (st, sp.WEIGHTS["theme"])])
        total = sp.clamp(total) if total is not None else 50.0

        sub = py.get("sub") or {}
        d = abs(total - py["score"])
        worst = max(worst, d)
        flag = "" if d < 0.05 else "  <== 偏差"
        def f(v):
            return "  --  " if v is None else "%6.2f" % v
        cpp = {"growth": sg, "profit": spf, "quality": sq,
               "valuation": sv, "momentum": sm, "theme": st}
        bad = [k for k in cpp
               if (sub.get(k) is None) != (cpp[k] is None)
               or (sub.get(k) is not None and abs(sub[k] - cpp[k]) > 0.05)]
        print("%-9s %8.2f %8.2f %7.3f%s  偏差维: %s"
              % (r["code"], py["score"], total, d, flag,
                 ",".join("%s(%s vs %s)" % (k, f(sub.get(k)).strip(), f(cpp[k]).strip())
                          for k in bad) or "无"))

    print("\n最大分差: %.4f" % worst)
    print("结论:", "一致" if worst < 0.05 else "存在偏差，需修正")


if __name__ == "__main__":
    main()
