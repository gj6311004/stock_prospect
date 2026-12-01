# -*- coding: utf-8 -*-
"""测东财财务接口的批量查询：体积、耗时、行数覆盖"""
import json
import re
import sys
import time
import urllib.parse
import urllib.request

WL = r"C:/Users/key/WorkBuddy/stock_prospect/atkb-box-stock/data/watchlist.txt"
BASE = "http://datacenter-web.eastmoney.com/api/data/v1/get"
COLS = ("SECUCODE,REPORT_DATE,REPORT_DATE_NAME,TOTALOPERATEREVETZ,PARENTNETPROFITTZ,"
        "XSMLL,XSJLL,ZCFZL,LD,EPSJB,MGJYXJJE,ROEJQ,TOTALOPERATEREVE,PARENTNETPROFIT")


def secu(s):
    return s[2:] + (".SH" if s[:2] == "sh" else ".SZ" if s[:2] == "sz" else ".BJ")


def fetch(filt, page_size):
    # 注意：空格必须是 %20，不能是 quote_plus 的 '+'，否则东财的过滤器解析器报 400
    qs = ("reportName=RPT_F10_FINANCE_MAINFINADATA&columns=%s&filter=%s"
          "&pageNumber=1&pageSize=%d&sortColumns=REPORT_DATE&sortTypes=-1"
          "&source=WEB&client=WEB"
          % (COLS, urllib.parse.quote(filt, safe=""), page_size))
    req = urllib.request.Request(BASE + "?" + qs, headers={
        "User-Agent": "Mozilla/5.0", "Referer": "https://data.eastmoney.com/"})
    t0 = time.time()
    raw = urllib.request.urlopen(req, timeout=25).read()
    dt = time.time() - t0
    return raw, dt


def main():
    syms = [s.strip().lower() for s in open(WL, encoding="utf-8").read().split()
            if re.fullmatch(r"(sh|sz|bj)\d{6}", s.strip().lower())]
    print("标的", len(syms))

    for n in (15, 20):
        batch = syms[:n]
        filt = "(SECUCODE in (" + ",".join('"%s"' % secu(s) for s in batch) + "))"
        raw, dt = fetch(filt, n * 22)
        d = json.loads(raw.decode("utf-8"))
        res = d.get("result") or {}
        rows = res.get("data") or []
        from collections import Counter
        c = Counter(r["SECUCODE"] for r in rows)
        print("批 %2d 只 -> %.2fs %6d bytes rows=%d 覆盖=%d 每只行数=%s msg=%s"
              % (n, dt, len(raw), len(rows), len(c),
                 sorted(set(c.values())), d.get("message") or ""))
        if rows:
            print("   count响应字段:", res.get("count"), "pages:", res.get("pages"))


if __name__ == "__main__":
    main()
