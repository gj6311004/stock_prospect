#pragma once
// ============================================================
// 东财数据中心：财务指标 / 一致预期 / 估值快照
//
// 关键取舍：`columns=` 让服务器只返回需要的字段。
//   columns=ALL 单只 84KB（20 期 × 165 字段），ArduinoJson 解析要 250KB+；
//   只取 13 个字段后 7.5KB，普通 SRAM 就够。
//
// 实测（2026-12）：
//   财务 603019  columns=ALL 84178B / 0.41s，13 字段 7507B / 0.27s
//   一致预期 500-660B，估值 719B
//   多股 in (...) 语法最多 2 只，3 只就返回"服务器繁忙"，所以不做批量
//
// 分成两层，是为了配合按天缓存：
//   FinFacts     —— 接口原样返回的事实（财报/行业/概念/PEG_CAR），按天缓存
//   factsToMetrics —— 事实 + 实时 PE/PB -> 打分输入，每次刷新都重算
// ============================================================
#include <Arduino.h>
#include <ArduinoJson.h>

#include "net_http.h"
#include "score6.h"

#define EM_REFERER "https://data.eastmoney.com/"

// 财务：只要这 13 个字段，正好够算成长/盈利/质量三维
#define EM_FIN_COLS                                                          \
    "SECUCODE,REPORT_DATE,TOTALOPERATEREVETZ,PARENTNETPROFITTZ,XSMLL,"      \
    "XSJLL,ZCFZL,LD,EPSJB,MGJYXJJE,ROEJQ,TOTALOPERATEREVE,PARENTNETPROFIT"

// 一致预期：行业/概念标签 + 未来三年 EPS + 目标价
#define EM_PRED_COLS                                                         \
    "SECURITY_CODE,INDUSTRY_BOARD,CONCEPTINDEX_BOARD,EPS1,EPS2,EPS3,EPS4,"   \
    "YEAR1,YEAR2,YEAR3,YEAR4,DEC_AIMPRICEMAX,RATING_ORG_NUM"

// 估值：PEG 只能从这里拿，PE/PB 用来补快照缺值
#define EM_VAL_COLS "SECURITY_CODE,PEG_CAR,PE_TTM,PB_MRQ,BOARD_NAME,TRADE_DATE"

// 接口原始事实。纯 POD，可直接写盘（cache.h 依赖这一点）
struct FinFacts {
    float revYoy    = NAN, npYoy = NAN, fcstGrowth = NAN;
    float revCagr3  = NAN, npCagr3 = NAN;
    float roe       = NAN, grossMargin = NAN, netMargin = NAN;
    float debtRatio = NAN, cashRatio = NAN, currentRatio = NAN;
    float pegCar    = NAN;      // 东财 PEG_CAR 原值
    float peVal     = NAN;      // 估值接口的 PE/PB，仅当快照缺值时兜底
    float pbVal     = NAN;
    float target    = NAN;      // 机构一致目标价
    int32_t orgNum  = 0;
    uint8_t okFin = 0, okPred = 0, okVal = 0;
    char industry[48]  = {0};   // UTF-8
    char concepts[768] = {0};   // UTF-8，赛道词典匹配用
};

struct StockFin {
    FinFacts f;                 // 可缓存的事实
    Metrics  m;                 // 由 f + 实时行情推导，不缓存
};

// ------------------------------------------------------------ 工具 ---

// 接口值 -> float，"-" / "" / null 一律当缺失
static inline float jnum(JsonVariant v) {
    if (v.isNull()) return NAN;
    if (v.is<const char *>()) {
        const char *s = v.as<const char *>();
        if (!s || !s[0] || !strcmp(s, "-") || !strcmp(s, "--")) return NAN;
        return strtof(s, nullptr);
    }
    return v.as<float>();
}

// sortCol 为 nullptr 表示不排序。
// 注意：不同报表的排序列名不一样——财务表用 REPORT_DATE，
// 估值表只有 TRADE_DATE，传错会返回 "REPORT_DATE排序列不存在"。
static inline String emUrl(const char *report, const char *columns,
                           const String &filter, int pageSize, const char *sortCol) {
    String u = "http://datacenter-web.eastmoney.com/api/data/v1/get?reportName=";
    u += report;
    u += "&columns=";
    u += columns;
    u += "&filter=";
    u += filter;
    u += "&pageNumber=1&pageSize=";
    u += pageSize;
    if (sortCol) {
        u += "&sortColumns=";
        u += sortCol;
        u += "&sortTypes=-1";
    }
    u += "&source=WEB&client=WEB";
    return u;
}

// 按年复合增速：series 已按年份升序，元素个数 >=2
static inline float cagrOf(const uint16_t *yrs, const float *vals, int n, int years) {
    if (n < 2) return NAN;
    int li = n - 1;
    int bi = (n >= years + 1) ? (n - 1 - years) : 0;
    float lv = vals[li], bv = vals[bi];
    if (!(bv > 0) || !(lv > 0)) return NAN;
    int span = (int)yrs[li] - (int)yrs[bi];
    if (span < 1) span = 1;
    float g = (powf(lv / bv, 1.0f / (float)span) - 1.0f) * 100.0f;
    if (!isfinite(g)) return NAN;
    if (g < -99.0f) g = -99.0f;
    if (g > 300.0f) g = 300.0f;
    return g;
}

// ------------------------------------------------------ 财务主表 ---
// 20 期报告 = 5 个年报，够算 3 年 CAGR
static bool fetchF10(Http &http, const String &secu, FinFacts &f) {
    String filter = "(SECUCODE%3D%22";
    filter += secu;
    filter += "%22)";
    String url = emUrl("RPT_F10_FINANCE_MAINFINADATA", EM_FIN_COLS, filter, 20,
                       "REPORT_DATE");

    HttpResp r = http.get(url, EM_REFERER, 15000);
    if (!r.ok()) return false;

    JsonDocument doc;
    if (deserializeJson(doc, r.body) != DeserializationError::Ok) return false;
    JsonArray data = doc["result"]["data"];
    if (data.isNull() || data.size() == 0) return false;

    // 年报序列（升序存放），用于 ROE 与营收/净利 3 年 CAGR
    uint16_t yr[8];
    float rev[8], npf[8], roeA[8];
    int na = 0;

    bool first = true;
    for (JsonObject row : data) {
        const char *d = row["REPORT_DATE"] | "";
        int y = atoi(d);

        if (first) {                       // 最新一期：同比/利润率/负债率等
            first = false;
            f.revYoy      = jnum(row["TOTALOPERATEREVETZ"]);
            f.npYoy       = jnum(row["PARENTNETPROFITTZ"]);
            f.grossMargin = jnum(row["XSMLL"]);
            f.netMargin   = jnum(row["XSJLL"]);
            f.debtRatio   = jnum(row["ZCFZL"]);
            f.currentRatio= jnum(row["LD"]);

            float eps = jnum(row["EPSJB"]);
            float ocf = jnum(row["MGJYXJJE"]);
            // 现金流质量：每股经营现金流 / 每股收益，只有 EPS>0 才有意义
            if (!isnan(eps) && eps > 0 && !isnan(ocf)) f.cashRatio = ocf / eps;

            float roe0 = jnum(row["ROEJQ"]);
            if (!isnan(roe0)) {
                // 非年报期按月份年化：3 个月 ×4、6 个月 ×2、9 个月 ×4/3
                int mm = 12;
                if (strlen(d) >= 7) {
                    int mo = atoi(d + 5);
                    if (mo == 3) mm = 3; else if (mo == 6) mm = 6;
                    else if (mo == 9) mm = 9;
                }
                f.roe = (mm < 12) ? roe0 * 12.0f / (float)mm : roe0;
            }
        }

        // 年报行：只收 12-31
        if (strlen(d) >= 10 && !strncmp(d + 5, "12-31", 5) && na < 8) {
            yr[na]   = (uint16_t)y;
            rev[na]  = jnum(row["TOTALOPERATEREVE"]);
            npf[na]  = jnum(row["PARENTNETPROFIT"]);
            roeA[na] = jnum(row["ROEJQ"]);
            na++;
        }
    }
    f.okFin = 1;

    // 反转为升序（接口按时间倒序返回）
    for (int i = 0; i < na / 2; i++) {
        uint16_t ty = yr[i]; yr[i] = yr[na - 1 - i]; yr[na - 1 - i] = ty;
        float tf;
        tf = rev[i]; rev[i] = rev[na - 1 - i]; rev[na - 1 - i] = tf;
        tf = npf[i]; npf[i] = npf[na - 1 - i]; npf[na - 1 - i] = tf;
        tf = roeA[i]; roeA[i] = roeA[na - 1 - i]; roeA[na - 1 - i] = tf;
    }

    // 有效年报（数值非缺失）才参与 CAGR，缺值的年份不能当 0
    uint16_t yrV[8];
    float revV[8];
    int nRev = 0, nNp = 0;
    uint16_t yrN[8];
    float npV[8];
    for (int i = 0; i < na; i++) {
        if (!isnan(rev[i])) { yrV[nRev] = yr[i]; revV[nRev] = rev[i]; nRev++; }
        if (!isnan(npf[i])) { yrN[nNp] = yr[i]; npV[nNp] = npf[i]; nNp++; }
    }
    f.revCagr3 = cagrOf(yrV, revV, nRev, 3);
    f.npCagr3  = cagrOf(yrN, npV, nNp, 3);      // 供 PEG 兜底用

    // ROE 优先取最近年报，没有就用已年化的报告期值（上面已算）
    for (int i = na - 1; i >= 0; i--) {
        if (!isnan(roeA[i])) { f.roe = roeA[i]; break; }
    }
    return true;
}

// -------------------------------------------------- 一致预期 + 标签 ---
static bool fetchPred(Http &http, const String &code, FinFacts &f) {
    String filter = "(SECURITY_CODE%3D%22";
    filter += code;
    filter += "%22)";
    String url = emUrl("RPT_WEB_RESPREDICT", EM_PRED_COLS, filter, 1, nullptr);

    HttpResp r = http.get(url, EM_REFERER, 12000);
    if (!r.ok()) return false;

    JsonDocument doc;
    if (deserializeJson(doc, r.body) != DeserializationError::Ok) return false;
    JsonArray data = doc["result"]["data"];
    if (data.isNull() || data.size() == 0) return false;
    JsonObject o = data[0];

    const char *ind = o["INDUSTRY_BOARD"] | "";
    const char *con = o["CONCEPTINDEX_BOARD"] | "";
    strncpy(f.industry, ind, sizeof(f.industry) - 1);
    strncpy(f.concepts, con, sizeof(f.concepts) - 1);

    f.target = jnum(o["DEC_AIMPRICEMAX"]);
    float org = jnum(o["RATING_ORG_NUM"]);
    f.orgNum = isnan(org) ? 0 : (int)org;

    // 一致预期增速：用 EPS2/EPS1 - 1（与 Python 的 series[1]/eps1 一致）
    float e1 = jnum(o["EPS1"]);
    float e2 = jnum(o["EPS2"]);
    if (!isnan(e1) && e1 > 0 && !isnan(e2) && e2 > 0) {
        f.fcstGrowth = (e2 / e1 - 1.0f) * 100.0f;
    }

    f.okPred = 1;
    return true;
}

// ------------------------------------------------------------ 估值 ---
// PEG 只能从这个接口拿：东财的 PEG_CAR 与「PE / 净利3年CAGR」并不相等
// （603019 实测 2.74 vs 3.24），推算出来会有偏差，所以单独取一次
static bool fetchValue(Http &http, const String &code, FinFacts &f) {
    String filter = "(SECURITY_CODE%3D%22";
    filter += code;
    filter += "%22)";
    String url = emUrl("RPT_VALUEANALYSIS_DET", EM_VAL_COLS, filter, 1,
                       "TRADE_DATE");

    HttpResp r = http.get(url, EM_REFERER, 12000);
    if (!r.ok()) return false;

    JsonDocument doc;
    if (deserializeJson(doc, r.body) != DeserializationError::Ok) return false;
    JsonArray data = doc["result"]["data"];
    if (data.isNull() || data.size() == 0) return false;
    JsonObject o = data[0];

    f.pegCar = jnum(o["PEG_CAR"]);
    f.peVal  = jnum(o["PE_TTM"]);
    f.pbVal  = jnum(o["PB_MRQ"]);
    if (!f.industry[0]) {
        const char *b = o["BOARD_NAME"] | "";
        strncpy(f.industry, b, sizeof(f.industry) - 1);
    }
    f.okVal = 1;
    return true;
}

// ------------------------------------------------------------ 汇总 ---
static void fetchAllFin(Http &http, const String &code, const char *market, FinFacts &f) {
    f = FinFacts();

    String secu = code + ".";
    secu += market;

    fetchF10(http, secu, f);
    fetchPred(http, code, f);
    fetchValue(http, code, f);
}

// 事实 + 实时 PE/PB -> 打分输入。每次刷新都走一遍，保证估值维度跟着行情走。
static inline void factsToMetrics(const FinFacts &f, float peSnap, float pbSnap,
                                  Metrics &m) {
    m = Metrics();

    m.revYoy      = f.revYoy;
    m.npYoy       = f.npYoy;
    m.fcstGrowth  = f.fcstGrowth;
    m.revCagr3    = f.revCagr3;
    m.npCagr3     = f.npCagr3;
    m.roe         = f.roe;
    m.grossMargin = f.grossMargin;
    m.netMargin   = f.netMargin;
    m.debtRatio   = f.debtRatio;
    m.cashRatio   = f.cashRatio;
    m.currentRatio= f.currentRatio;

    // 快照优先，缺失时才用估值接口的存档值
    m.peTtm = !isnan(peSnap) ? peSnap : f.peVal;
    m.pb    = !isnan(pbSnap) ? pbSnap : f.pbVal;

    // PEG：东财值优先，否则用一致预期增速，再退到净利 3 年 CAGR
    if (!isnan(f.pegCar) && f.pegCar > 0) {
        m.peg = f.pegCar;
    } else if (!isnan(m.peTtm) && m.peTtm > 0) {
        if (!isnan(f.fcstGrowth) && f.fcstGrowth > 1) {
            m.peg = m.peTtm / f.fcstGrowth;
        } else if (!isnan(f.npCagr3) && f.npCagr3 > 1) {
            m.peg = m.peTtm / f.npCagr3;
        }
    }
}
