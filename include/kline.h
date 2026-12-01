#pragma once
// ============================================================
// 日 K 线抓取与指标计算
//
// 源序: 新浪 K 线(不复权, ~0.17s) → 只有在检测到除权时才补一张
//       新浪前复权因子表(qfq.js, 675 字节, ~0.20s) 做换算
//       两条都不成时，才落到东财 fqt=1(前复权)
//
// 前复权是必须的：除权日会出现"假跌"。乐鑫科技 2026 年 10 转 4，
// 除权基准 170.00 → 121.07，不复权口径下年初至今算成 -3.2%，
// 真实是 +35.9%，趋势分差 11.7 分（79.8 vs 91.5）。
//
// 为什么不用东财当主源：东财限流很凶，连接会直接挂起（返回空包），
// 每只白等一次超时才退到别的源，58 只就慢得肉眼可见。
// 新浪的不复权 K 线 + 它自己的复权因子，还原出来与腾讯 qfq 完全一致
// （乐鑫 ytd +35.87% / 回撤 -6.61%，逐位对得上），却只要 0.17s。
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
#include <time.h>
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

// ---------------------------------------------------- 新浪前复权因子 ---
// 新浪除了 K 线，还单独给一张复权因子表，只有几百字节：
//
//   var sh688018qfq={"total":8,"data":[
//       {"d":"2026-06-05","f":"1.0000000000000000"},
//       {"d":"2025-06-04","f":"1.4041633526690000"},
//       {"d":"2024-05-16","f":"1.9671182652457000"}, ...]}
//
// 语义：对日期 D，取 d <= D 里最大的那条，前复权价 = 原价 / f。
// 乐鑫 10 转 4 那次正好是 1.404163，170.00 / 1.404163 = 121.07。
//
// 表本身是降序的（最近一次除权在前），所以查找时"第一个 d <= date
// 的条目"就是答案，不用排序。最后一条是 1900-01-01 的哨兵。

struct QfqFac { int d; float f; };     // d = YYYYMMDD
#define QFQ_MAX  32                    // 解析时的上限
#define QFQ_KEEP 8                     // 真正落盘的条数，够覆盖 320 个交易日

// 最近一次 fetchKline 用到的因子表，供 cacheWriteKline 连带存盘。
// day 存的是"自 1970 的天数"（不是 YYYYMMDD），用来判断是否过期。
struct QfqSet {
    int      n;
    uint32_t day;
    QfqFac   f[QFQ_KEEP];
};

static QfqSet gQfq = {};

// 因子超过 30 天就重取：除权不常有，但拖太久会漏掉新的那次。
// 时间不可知（NTP 没同步）时不判过期，否则每次开机都白拉一遍。
static inline bool qfqStale(uint32_t day) {
    if (day == 0) return false;
    uint32_t now = (uint32_t)(time(nullptr) / 86400);
    if (now < 20000) return false;
    return now > day && (now - day) > 30;
}

static inline int parseQfq(const String &body, QfqFac *t, int maxN) {
    int pos = body.indexOf("\"data\"");
    if (pos < 0) return 0;
    const char *p = body.c_str();
    int n = 0;
    while (n < maxN) {
        int d1 = body.indexOf("\"d\":\"", pos);
        if (d1 < 0) break;
        int f1 = body.indexOf("\"f\":\"", d1);
        if (f1 < 0) break;
        // "2026-06-05" -> 20260605（atoi 遇 '-' 自然截止）
        int ymd = atoi(p + d1 + 5) * 10000 + atoi(p + d1 + 10) * 100 + atoi(p + d1 + 13);
        float f = strtof(p + f1 + 5, nullptr);
        if (ymd > 19000101 && f > 0) {          // 顺带滤掉格式不对的广告插页
            t[n].d = ymd;
            t[n].f = f;
            n++;
        }
        pos = f1 + 5;
    }
    return n;
}

static inline float qfqFactor(const QfqFac *t, int n, int ymd) {
    for (int i = 0; i < n; i++)
        if (t[i].d <= ymd) return t[i].f;
    return 1.0f;
}

static inline void applyQfq(KBars &b, const QfqFac *t, int n) {
    for (int i = 0; i < b.n; i++) {
        int ymd = (2000 + b.year[i]) * 10000 + b.mon[i] * 100 + b.day[i];
        float f = qfqFactor(t, n, ymd);
        if (f <= 0.0f || fabsf(f - 1.0f) < 0.0001f) continue;
        b.open[i] /= f;
        b.high[i] /= f;
        b.low[i]  /= f;
        b.close[i] /= f;
    }
}

// 有没有除权迹象：单日跌超 8.5% 在 A 股只可能是除权除息或跌停。
// 跌停的跌幅是"整数档"（主板 -10%、创业/科创 -20%，四舍五入到分只有几分钱抖动），
// 而除权是任意小数（10 转 4 是 -28.8%），据此把跌停排掉 ——
// 不排的话 58 只里能有三四十只在回调日误报，每次刷新白跑 6~8 秒。
// 真除权恰好落在 -10% 这种概率极低，且盘里有因子缓存时不再走这条判断（见 fetchKline）。
static inline bool needQfq(const KBars &b) {
    for (int i = 1; i < b.n; i++) {
        if (b.close[i - 1] <= 0) continue;
        float r = (b.close[i] / b.close[i - 1] - 1.0f) * 100.0f;
        if (r > -8.5f) continue;
        if (r > -10.5f && r < -9.5f) continue;      // 主板跌停
        if (r > -20.5f && r < -19.5f) continue;     // 创业/科创跌停
        return true;
    }
    return false;
}

// -------------------------------------------------------------- 抓取 ---

// 新浪 K 线：明文，不复权，最快最稳
static inline bool sinaKline(Http &http, const char *sym, KBars &out) {
    String url = "http://money.finance.sina.com.cn/quotes_service/api/json_v2.php/"
                 "CN_MarketData.getKLineData?symbol=";
    url += sym;
    url += "&scale=240&ma=no&datalen=320";
    HttpResp r = http.get(url, "https://finance.sina.com.cn/", 9000);
    return r.ok() && parseSinaKline(r.body, out) >= 30;
}

// 新浪复权因子：换算成前复权
static inline bool sinaQfq(Http &http, const char *sym, KBars &out) {
    String url = "http://finance.sina.com.cn/realstock/company/";
    url += sym;
    url += "/qfq.js";
    HttpResp r = http.get(url, "https://finance.sina.com.cn/", 6000);
    if (!r.ok()) return false;
    QfqFac t[QFQ_MAX];
    int n = parseQfq(r.body, t, QFQ_MAX);
    if (n <= 0) return false;
    applyQfq(out, t, n);

    gQfq.n   = (n < QFQ_KEEP) ? n : QFQ_KEEP;     // 表是降序，前几条就是最近的
    gQfq.day = (uint32_t)(time(nullptr) / 86400);
    memcpy(gQfq.f, t, sizeof(QfqFac) * gQfq.n);
    return true;
}

// 东财：fqt=1 直接给前复权，现在只做兜底
static inline bool emKline(Http &http, const char *sym, KBars &out) {
    String s(sym);
    String code = s.substring(2);
    String secid = s.startsWith("sh") ? (String("1.") + code) : (String("0.") + code);
    String url = "http://push2his.eastmoney.com/api/qt/stock/kline/get?secid=";
    url += secid;
    url += "&fields1=f1,f2,f3&fields2=f51,f52,f53,f54,f55,f56"
           "&klt=101&fqt=1&end=20500101&lmt=320";
    HttpResp r = http.get(url, "https://quote.eastmoney.com/", 6000);
    return r.ok() && parseEmKline(r.body, out) >= 30;
}

// 主力路径只有一次请求：没除权的股票（绝大多数）到此为止。
//
// known：上一次存在盘里的因子表。跌停会让 needQfq 误报（-10% 看着也像除权），
// 若每次都去拉因子，58 只里能有三四十只中招，每次刷新白跑 6~8 秒。
// 有了这个缓存，误报的股票只是第一次多花 0.2 秒，之后 30 天都不用再问。
static inline bool fetchKline(Http &http, const char *sym, KBars &out,
                              const QfqSet *known = nullptr) {
    out.n = 0;
    gQfq.n = 0;
    gQfq.day = 0;
    if (sinaKline(http, sym, out)) {
        // 盘里有这只的因子表：直接精确换算，零请求。
        // 这一条同时兜住了 needQfq 偶尔的漏判（除权幅度刚好卡在跌停档上）。
        if (known && known->n > 0 && !qfqStale(known->day)) {
            applyQfq(out, known->f, known->n);
            gQfq = *known;
            return true;
        }
        if (!needQfq(out)) return true;          // 没除权，不复权 == 前复权
        if (sinaQfq(http, sym, out)) return true; // 有除权：一次 675B 的换算
        // 因子没拿到，退回东财要现成的前复权
    }
    return emKline(http, sym, out);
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
