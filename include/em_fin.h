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
//   一致预期 1405B，估值 719B
//   多股 in (...) 语法最多 2 只，3 只就返回"服务器繁忙"，所以不做批量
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

struct StockFin {
    Metrics m;                      // 五维输入（动量不在这里）
    char    industry[48]  = {0};    // UTF-8
    char    concepts[768] = {0};    // UTF-8，用于赛道词典匹配
    float   target = NAN;           // 机构目标价
    int     orgNum = 0;
    bool    okFin = false, okPred = false, okVal = false;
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
static bool fetchF10(Http &http, const String &secu, StockFin &sf) {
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
            sf.m.revYoy      = jnum(row["TOTALOPERATEREVETZ"]);
            sf.m.npYoy       = jnum(row["PARENTNETPROFITTZ"]);
            sf.m.grossMargin = jnum(row["XSMLL"]);
            sf.m.netMargin   = jnum(row["XSJLL"]);
            sf.m.debtRatio   = jnum(row["ZCFZL"]);
            sf.m.currentRatio= jnum(row["LD"]);

            float eps = jnum(row["EPSJB"]);
            float ocf = jnum(row["MGJYXJJE"]);
            // 现金流质量：每股经营现金流 / 每股收益，只有 EPS>0 才有意义
            if (!isnan(eps) && eps > 0 && !isnan(ocf)) sf.m.cashRatio = ocf / eps;

            float roe0 = jnum(row["ROEJQ"]);
            if (!isnan(roe0)) {
                // 非年报期按月份年化：3 个月 ×4、6 个月 ×2、9 个月 ×4/3
                int mm = 12;
                if (strlen(d) >= 7) {
                    int mo = atoi(d + 5);
                    if (mo == 3) mm = 3; else if (mo == 6) mm = 6;
                    else if (mo == 9) mm = 9;
                }
                sf.m.roe = (mm < 12) ? roe0 * 12.0f / (float)mm : roe0;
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
    sf.okFin = true;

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
    sf.m.revCagr3 = cagrOf(yrV, revV, nRev, 3);
    sf.m.npCagr3  = cagrOf(yrN, npV, nNp, 3);      // 供 PEG 兜底用

    // ROE 优先取最近年报，没有就用已年化的报告期值（上面已算）
    for (int i = na - 1; i >= 0; i--) {
        if (!isnan(roeA[i])) { sf.m.roe = roeA[i]; break; }
    }
    return true;
}

// -------------------------------------------------- 一致预期 + 标签 ---
static bool fetchPred(Http &http, const String &code, StockFin &sf) {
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
    strncpy(sf.industry, ind, sizeof(sf.industry) - 1);
    strncpy(sf.concepts, con, sizeof(sf.concepts) - 1);

    sf.target = jnum(o["DEC_AIMPRICEMAX"]);
    float org = jnum(o["RATING_ORG_NUM"]);
    sf.orgNum = isnan(org) ? 0 : (int)org;

    // 一致预期增速：用 EPS2/EPS1 - 1（与 Python 的 series[1]/eps1 一致）
    float e1 = jnum(o["EPS1"]);
    float e2 = jnum(o["EPS2"]);
    if (!isnan(e1) && e1 > 0 && !isnan(e2) && e2 > 0) {
        sf.m.fcstGrowth = (e2 / e1 - 1.0f) * 100.0f;
    }

    sf.okPred = true;
    return true;
}

// ------------------------------------------------------------ 估值 ---
// PEG 只能从这个接口拿：东财的 PEG_CAR 与「PE / 净利3年CAGR」并不相等
// （603019 实测 2.74 vs 3.24），推算出来会有偏差，所以单独取一次
static bool fetchValue(Http &http, const String &code, StockFin &sf, float &pegCar) {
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

    pegCar = jnum(o["PEG_CAR"]);
    if (isnan(sf.m.peTtm)) sf.m.peTtm = jnum(o["PE_TTM"]);
    if (isnan(sf.m.pb))    sf.m.pb    = jnum(o["PB_MRQ"]);
    if (!sf.industry[0]) {
        const char *b = o["BOARD_NAME"] | "";
        strncpy(sf.industry, b, sizeof(sf.industry) - 1);
    }
    sf.okVal = true;
    return true;
}

// ------------------------------------------------------------ 汇总 ---
// pe/pb 来自腾讯快照，先填进 Metrics，估值接口只在缺值时补
static void fetchAllFin(Http &http, const String &code, const char *market,
                        float peTtm, float pb, StockFin &sf) {
    sf = StockFin();
    sf.m.peTtm = peTtm;
    sf.m.pb    = pb;

    String secu = code + ".";
    secu += market;

    fetchF10(http, secu, sf);
    fetchPred(http, code, sf);

    float pegCar = NAN;
    fetchValue(http, code, sf, pegCar);

    // PEG：东财值优先，否则用一致预期增速，再退到净利 3 年 CAGR
    if (!isnan(pegCar) && pegCar > 0) {
        sf.m.peg = pegCar;
    } else if (!isnan(sf.m.peTtm) && sf.m.peTtm > 0) {
        if (!isnan(sf.m.fcstGrowth) && sf.m.fcstGrowth > 1) {
            sf.m.peg = sf.m.peTtm / sf.m.fcstGrowth;
        } else if (!isnan(sf.m.npCagr3) && sf.m.npCagr3 > 1) {
            sf.m.peg = sf.m.peTtm / sf.m.npCagr3;
        }
    }
}
