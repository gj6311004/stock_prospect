#pragma once
// ============================================================
// 日 K 线抓取与指标计算
//
// 源序: 个股 东财 fqt=1 前复权(~0.21s) → 新浪 不复权(兜底, ~0.19s)
//       指数 新浪先行（无除权，两者等价）
// 腾讯 ifzq 走明文会 302 跳转，这里不用它；它的 qfq 口径与东财 fqt=1 一致。
//
// 320 根 × (开/高/低/收 4×4B + 年/月/日 3B) ≈ 6.0KB。
// 打分只用 close；开高低是给 K 线页画蜡烛的，同一份响应里本来就有，
// 不额外发请求，留着不亏。
//
// 320 个交易日 ≈ 15 个月，够 365 自然日那档用（一年约 243 个交易日），
// 所以 datalen 不用加大。
// ============================================================
#include <Arduino.h>
#include <math.h>
#include "net_http.h"

#define KLINE_MAX 320

struct KBars {
    float   open[KLINE_MAX];
    float   high[KLINE_MAX];
    float   low[KLINE_MAX];
    float   close[KLINE_MAX];
    uint8_t year[KLINE_MAX];      // 距 2000 年
    uint8_t mon[KLINE_MAX];       // 1-12，给 K 线页标起止月份
    uint8_t day[KLINE_MAX];       // 1-31，"365 天"档要按自然日截窗口，只有年月不够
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

// 一根 K 线是否是有效记录（收盘价与年份都得像样）
static inline bool kbarOk(float c, int yr) { return c > 0 && yr > 1990; }

// ---------------------------------------------------------- 解析：新浪 ---
// [{"day":"2025-08-06","open":"69.35","high":"76.05","low":"69.21","close":"68.92",...}]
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

        int o1 = body.indexOf("\"open\":\"", de);
        int h1 = body.indexOf("\"high\":\"", de);
        int l1 = body.indexOf("\"low\":\"", de);
        int c1 = body.indexOf("\"close\":\"", de);
        if (o1 < 0 || h1 < 0 || l1 < 0 || c1 < 0) break;

        float ov = strtof(p + o1 + 8, nullptr);
        float hv = strtof(p + h1 + 8, nullptr);
        float lv = strtof(p + l1 + 7, nullptr);
        float cv = strtof(p + c1 + 9, nullptr);
        int yr = atoi(p + ds);
        int mo = atoi(p + ds + 5);
        int dy = atoi(p + ds + 8);

        if (kbarOk(cv, yr)) {
            int i = out.n;
            out.open[i]  = ov > 0 ? ov : cv;      // 缺字段时退化成十字星
            out.high[i]  = hv > 0 ? hv : cv;
            out.low[i]   = lv > 0 ? lv : cv;
            out.close[i] = cv;
            out.year[i]  = (uint8_t)(yr - 2000);
            out.mon[i]   = (uint8_t)(mo > 0 && mo <= 12 ? mo : 0);
            out.day[i]   = (uint8_t)(dy > 0 && dy <= 31 ? dy : 0);
            out.n++;
        }
        pos = c1 + 9;
    }
    return out.n;
}

// ---------------------------------------------------------- 解析：东财 ---
// fields2 = f51..f56 → "日期,开,收,高,低,量"
// "klines":["2026-09-01,88.00,86.67,89.10,87.20,410164",...]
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

        int c1 = body.indexOf(',', q1 + 1);          // 日期后
        int c2 = (c1 < 0) ? -1 : body.indexOf(',', c1 + 1);   // 开盘后
        int c3 = (c2 < 0) ? -1 : body.indexOf(',', c2 + 1);   // 收盘后
        int c4 = (c3 < 0) ? -1 : body.indexOf(',', c3 + 1);   // 最高后
        if (c4 < 0 || c4 > q2) break;

        float ov = strtof(p + c1 + 1, nullptr);
        float cv = strtof(p + c2 + 1, nullptr);
        float hv = strtof(p + c3 + 1, nullptr);
        float lv = strtof(p + c4 + 1, nullptr);
        int yr = atoi(p + q1 + 1);
        int mo = atoi(p + q1 + 6);
        int dy = atoi(p + q1 + 9);

        if (kbarOk(cv, yr)) {
            int i = out.n;
            out.open[i]  = ov > 0 ? ov : cv;
            out.high[i]  = hv > 0 ? hv : cv;
            out.low[i]   = lv > 0 ? lv : cv;
            out.close[i] = cv;
            out.year[i]  = (uint8_t)(yr - 2000);
            out.mon[i]   = (uint8_t)(mo > 0 && mo <= 12 ? mo : 0);
            out.day[i]   = (uint8_t)(dy > 0 && dy <= 31 ? dy : 0);
            out.n++;
        }
        pos = q2 + 1;
    }
    return out.n;
}

// -------------------------------------------------------------- 抓取 ---
// 个股：东财 fqt=1（前复权，与 stock_prospect.py 的腾讯 qfq 同口径）→ 新浪兜底
// 指数：新浪先行（指数没有除权，不复权 == 前复权，还能少给东财一次请求）
//
// 为什么个股必须前复权：新浪那个接口只给不复权数据，除权日会出现"假跌"。
// 乐鑫科技 2026 年 10 转 4，除权基准 170.00 → 121.07，不复权口径下
// 年初至今算成 -3.2%，真实是 +35.9%，趋势分差了 11.7 分（79.8 vs 91.5）。
//
// 代价：东财 0.21s / 新浪 0.19s，58 只多花约 1 秒，可以接受。

static inline bool isIndexSym(const char *sym) {
    return (sym[0] == 's' && sym[1] == 'h' && sym[2] == '0' && sym[3] == '0' && sym[4] == '0')
        || (sym[0] == 's' && sym[1] == 'z' && sym[2] == '3' && sym[3] == '9' && sym[4] == '9');
}

// 东财：fqt=1 前复权
static inline bool emKline(Http &http, const char *sym, KBars &out) {
    String s(sym);
    String code = s.substring(2);
    String secid = s.startsWith("sh") ? (String("1.") + code) : (String("0.") + code);
    String url = "http://push2his.eastmoney.com/api/qt/stock/kline/get?secid=";
    url += secid;
    url += "&fields1=f1,f2,f3&fields2=f51,f52,f53,f54,f55,f56"
           "&klt=101&fqt=1&end=20500101&lmt=320";
    HttpResp r = http.get(url, "https://quote.eastmoney.com/", 9000);
    return r.ok() && parseEmKline(r.body, out) >= 30;
}

// 新浪：不复权，只在东财拿不到时用（总比没有强）
static inline bool sinaKline(Http &http, const char *sym, KBars &out) {
    String url = "http://money.finance.sina.com.cn/quotes_service/api/json_v2.php/"
                 "CN_MarketData.getKLineData?symbol=";
    url += sym;
    url += "&scale=240&ma=no&datalen=320";
    HttpResp r = http.get(url, "https://finance.sina.com.cn/", 9000);
    return r.ok() && parseSinaKline(r.body, out) >= 30;
}

static inline bool fetchKline(Http &http, const char *sym, KBars &out) {
    out.n = 0;
    if (isIndexSym(sym)) {
        if (sinaKline(http, sym, out)) return true;
        return emKline(http, sym, out);
    }
    if (emKline(http, sym, out)) return true;
    return sinaKline(http, sym, out);
}

// -------------------------------------------------------------- 指标 ---
// 日期 → 连续天数（Howard Hinnant 的 days_from_civil，公历，无闰年分支）
static inline long kdaysFromCivil(int y, int m, int d) {
    y -= (m <= 2);
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097L + (long)doe - 719468L;
}

// 取"最近 days 个自然日"的起始下标。
// K 线页的 30/60/120/365 都按自然日算，所以一年就是一年，
// 不会变成 320 根（那已经是 15 个月了）。
static inline int kStartForDays(const KBars &b, int days) {
    int n = b.n;
    if (n <= 0) return 0;
    if (days <= 0) return n - 1;

    int i = n - 1, guard = 0;
    if (b.day[i] == 0 || b.mon[i] == 0) {          // 没日期就退回按根数
        return (n > days) ? n - days : 0;
    }
    long last = kdaysFromCivil(2000 + b.year[i], b.mon[i], b.day[i]);
    while (i > 0 && guard++ < KLINE_MAX) {
        int j = i - 1;
        if (b.day[j] == 0 || b.mon[j] == 0) break;
        if (last - kdaysFromCivil(2000 + b.year[j], b.mon[j], b.day[j]) > days) break;
        i = j;
    }
    return i;
}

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
