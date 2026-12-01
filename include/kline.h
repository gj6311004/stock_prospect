#pragma once
// ============================================================
// 日 K 线抓取与指标计算
//
// 源序: 新浪(明文 HTTP, ~0.19s) → 东财(明文 HTTP, ~0.21s)
// 腾讯 ifzq 走明文会 302 跳转，这里不用它。
//
// 只保留收盘价 + 年份，320 根约 1.6KB，不占 PSRAM。
// ============================================================
#include <Arduino.h>
#include <math.h>
#include "net_http.h"

#define KLINE_MAX 320

struct KBars {
    float   close[KLINE_MAX];
    uint8_t year[KLINE_MAX];
    int     n = 0;
};

struct KStats {
    float px, ma20, ma60, ma120, ret60, ytd, dd;
    int   n;
};

static inline void kstatsReset(KStats &s) {
    s.px = NAN; s.ma20 = NAN; s.ma60 = NAN; s.ma120 = NAN;
    s.ret60 = NAN; s.ytd = NAN; s.dd = NAN; s.n = 0;
}

// ---------------------------------------------------------- 解析：新浪 ---
// [{"day":"2025-08-06","open":"69.35",...,"close":"68.92","volume":"..."},...]
static inline int parseSinaKline(const String &body, KBars &out) {
    out.n = 0;
    const char *p = body.c_str();
    int pos = 0;
    while (out.n < KLINE_MAX) {
        int d = body.indexOf("\"day\":\"", pos);
        if (d < 0) break;
        int ds = d + 7;
        int de = body.indexOf('"', ds);
        if (de < 0) break;

        int c = body.indexOf("\"close\":\"", de);
        if (c < 0) break;
        int cs = c + 9;
        int ce = body.indexOf('"', cs);
        if (ce < 0) break;

        float v = strtof(p + cs, nullptr);      // 直接解析，不造临时 String
        int yr = atoi(p + ds);
        if (v > 0 && yr > 1990) {
            out.close[out.n] = v;
            out.year[out.n] = (uint8_t)(yr - 2000);
            out.n++;
        }
        pos = ce;
    }
    return out.n;
}

// ---------------------------------------------------------- 解析：东财 ---
// "klines":["2026-09-01,88.00,86.67",...]  fields2 = f51,f52,f53
static inline int parseEmKline(const String &body, KBars &out) {
    out.n = 0;
    int k = body.indexOf("\"klines\":[");
    if (k < 0) return 0;
    int pos = k + 10;
    const char *p = body.c_str();
    while (out.n < KLINE_MAX) {
        int q1 = body.indexOf('"', pos);
        if (q1 < 0) break;
        int q2 = body.indexOf('"', q1 + 1);
        if (q2 < 0) break;
        int c1 = body.indexOf(',', q1 + 1);
        int c2 = (c1 < 0) ? -1 : body.indexOf(',', c1 + 1);
        if (c2 < 0) break;
        float v = strtof(p + c2 + 1, nullptr);
        int yr = atoi(p + q1 + 1);
        if (v > 0 && yr > 1990) {
            out.close[out.n] = v;
            out.year[out.n] = (uint8_t)(yr - 2000);
            out.n++;
        }
        pos = q2 + 1;
    }
    return out.n;
}

// -------------------------------------------------------------- 抓取 ---
static inline bool fetchKline(Http &http, const char *sym, KBars &out) {
    out.n = 0;
    String s(sym);

    // 1) 新浪
    {
        String url = "http://money.finance.sina.com.cn/quotes_service/api/json_v2.php/"
                     "CN_MarketData.getKLineData?symbol=";
        url += sym;
        url += "&scale=240&ma=no&datalen=320";
        HttpResp r = http.get(url, "https://finance.sina.com.cn/", 9000);
        if (r.ok() && parseSinaKline(r.body, out) >= 30) return true;
    }

    // 2) 东财
    {
        String code = s.substring(2);
        String secid = s.startsWith("sh") ? (String("1.") + code) : (String("0.") + code);
        String url = "http://push2his.eastmoney.com/api/qt/stock/kline/get?secid=";
        url += secid;
        url += "&fields1=f1,f2,f3&fields2=f51,f52,f53,f54,f55,f56"
               "&klt=101&fqt=1&end=20500101&lmt=320";
        HttpResp r = http.get(url, "https://quote.eastmoney.com/", 9000);
        if (r.ok() && parseEmKline(r.body, out) >= 30) return true;
    }
    return false;
}

// -------------------------------------------------------------- 指标 ---
static inline void computeStats(const KBars &b, KStats &st) {
    kstatsReset(st);
    int n = b.n;
    st.n = n;
    if (n < 20) return;

    float px = b.close[n - 1];
    st.px = px;

    auto maOf = [&](int k) -> float {
        if (n < k) return NAN;
        float s = 0;
        for (int i = n - k; i < n; i++) s += b.close[i];
        return s / (float)k;
    };
    st.ma20 = maOf(20);
    st.ma60 = maOf(60);
    st.ma120 = maOf(120);

    // 近 60 日涨幅：对齐 Python 的 closes[-1-60]
    if (n > 60) {
        float base = b.close[n - 1 - 60];
        if (base > 0) st.ret60 = (px / base - 1.0f) * 100.0f;
    }

    // 年初至今：以最后一年为"今年"，取上一年最后一个交易日收盘为基准
    int lastYr = b.year[n - 1];
    int baseIdx = -1;
    for (int i = n - 1; i >= 0; i--) {
        if (b.year[i] != lastYr) { baseIdx = i; break; }
    }
    if (baseIdx >= 0 && b.close[baseIdx] > 0) {
        st.ytd = (px / b.close[baseIdx] - 1.0f) * 100.0f;
    }

    // 距近 250 日最高点的回撤
    int w = (n < 250) ? n : 250;
    float hi = 0;
    for (int i = n - w; i < n; i++) {
        if (b.close[i] > hi) hi = b.close[i];
    }
    if (hi > 0) st.dd = (px / hi - 1.0f) * 100.0f;
}
