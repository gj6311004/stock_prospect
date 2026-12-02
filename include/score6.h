#pragma once
// ============================================================
// 六维打分 —— 与 stock_prospect.py 逐行对齐
//   growth    成长性   0.22   净利同比/一致预期/营收同比/营收3年CAGR
//   profit    盈利能力 0.15   ROE/毛利率/净利率
//   quality   财务质量 0.13   资产负债率/现金流质量/流动比率
//   valuation 估值     0.15   PE/PEG/PB + 分位修正
//   momentum  趋势动量 0.20   均线/60日/年初至今/回撤 + 相对强弱
//   theme     赛道景气 0.15   行业与概念命中词典
// ============================================================
#include <math.h>
#include <string.h>
#include "scoring.h"
#include "theme_kw.h"

// 五个非动量维度的输入。缺失一律 NAN，wavgS 会自动剔除并归一化权重
struct Metrics {
    float revYoy = NAN, npYoy = NAN, fcstGrowth = NAN, revCagr3 = NAN;
    float roe = NAN, grossMargin = NAN, netMargin = NAN;
    float debtRatio = NAN, cashRatio = NAN, currentRatio = NAN;
    float peTtm = NAN, peg = NAN, pb = NAN, pePct = NAN, pbPct = NAN;
    // 不参与打分，只作为 PEG 的兜底增速（东财 PEG_CAR 取不到时用）
    float npCagr3 = NAN;
};

// ---------------------------------------------------------- 成长性 ---
static inline float scoreGrowth(const Metrics &m) {
    static const P2 REV[] = {{-40, 5}, {-20, 25}, {-5, 40}, {0, 50}, {10, 62},
                             {20, 72}, {35, 82}, {50, 90}, {80, 96}, {150, 100}};
    static const P2 NP[]  = {{-40, 5}, {-20, 20}, {-5, 35}, {0, 45}, {10, 60},
                             {20, 70}, {35, 82}, {50, 90}, {80, 96}, {200, 100}};
    static const P2 FC[]  = {{-30, 5}, {0, 40}, {10, 58}, {20, 70},
                             {35, 82}, {50, 90}, {80, 96}, {150, 100}};
    static const P2 CG[]  = {{-20, 10}, {0, 40}, {8, 55}, {15, 68},
                             {25, 80}, {40, 90}, {80, 98}};

    float sRev = lerpS(m.revYoy, REV, 10);
    float sNp  = lerpS(m.npYoy, NP, 10);
    float sFc  = lerpS(m.fcstGrowth, FC, 8);
    float sCg  = lerpS(m.revCagr3, CG, 7);

    float parts[4] = {sNp, sFc, sRev, sCg};
    float wts[4]   = {0.32f, 0.28f, 0.22f, 0.18f};
    return wavgS(parts, wts, 4);
}

// -------------------------------------------------------- 盈利能力 ---
static inline float scoreProfit(const Metrics &m) {
    static const P2 ROE[] = {{-10, 5}, {0, 25}, {5, 45}, {8, 55}, {12, 68},
                             {15, 76}, {20, 86}, {25, 92}, {35, 97}};
    static const P2 GM[]  = {{5, 25}, {15, 45}, {25, 60}, {35, 72},
                             {45, 82}, {60, 90}, {80, 96}};
    static const P2 NM[]  = {{-10, 5}, {0, 20}, {5, 40}, {10, 55},
                             {15, 68}, {20, 78}, {30, 90}};

    float sRoe = lerpS(m.roe, ROE, 9);
    float sGm  = lerpS(m.grossMargin, GM, 7);
    float sNm  = lerpS(m.netMargin, NM, 7);

    float parts[3] = {sRoe, sGm, sNm};
    float wts[3]   = {0.45f, 0.30f, 0.25f};
    return wavgS(parts, wts, 3);
}

// -------------------------------------------------------- 财务质量 ---
static inline float scoreQuality(const Metrics &m) {
    static const P2 DEBT[] = {{20, 95}, {35, 90}, {45, 82}, {55, 72},
                              {65, 58}, {75, 40}, {85, 22}, {95, 10}};
    static const P2 CASH[] = {{-1.0, 10}, {0, 30}, {0.3, 45}, {0.6, 62},
                              {1.0, 80}, {1.5, 92}, {2.5, 97}};
    static const P2 LIQ[]  = {{0.8, 20}, {1.0, 40}, {1.3, 60},
                              {1.6, 75}, {2.0, 86}, {3.0, 94}};

    float sDebt = lerpS(m.debtRatio, DEBT, 8);

    // Python: cr = None 时整段跳过；有值时先夹到 [-1.5, 3.0]
    float cr = m.cashRatio;
    if (!isnan(cr)) {
        if (cr < -1.5f) cr = -1.5f;
        if (cr > 3.0f) cr = 3.0f;
    }
    float sCash = lerpS(cr, CASH, 7);
    float sLiq  = lerpS(m.currentRatio, LIQ, 6);

    float parts[3] = {sDebt, sCash, sLiq};
    float wts[3]   = {0.50f, 0.30f, 0.20f};
    return wavgS(parts, wts, 3);
}

// ------------------------------------------------------------ 估值 ---
static inline float scoreValuation(const Metrics &m) {
    static const P2 PE[]  = {{0, 30}, {10, 95}, {18, 92}, {25, 85}, {35, 74},
                             {50, 62}, {70, 48}, {100, 34}, {150, 22}, {250, 12}};
    static const P2 PEG[] = {{0, 100}, {0.6, 92}, {1.0, 82}, {1.5, 68},
                             {2.0, 55}, {3.0, 40}, {5.0, 25}};
    static const P2 PB[]  = {{0.8, 95}, {1.5, 90}, {2.5, 82}, {4, 72},
                             {6, 60}, {8, 50}, {12, 36}, {20, 22}};

    // 亏损股 PE 失效，按 Python 版固定给 22 分，而不是当作缺失
    float sPe = (!isnan(m.peTtm) && m.peTtm <= 0) ? 22.0f : lerpS(m.peTtm, PE, 10);
    float sPeg = lerpS(m.peg, PEG, 7);
    float sPb  = lerpS(m.pb, PB, 8);

    float parts[3] = {sPe, sPeg, sPb};
    float wts[3]   = {0.50f, 0.30f, 0.20f};
    float score = wavgS(parts, wts, 3);
    if (isnan(score)) return score;

    // 行业内估值分位修正：PE 分位低 +6 / 高 -6，PB 分位低 +4 / 高 -4
    float adj = 0;
    if (!isnan(m.pePct)) adj += (m.pePct <= 20) ? 6.0f : ((m.pePct >= 80) ? -6.0f : 0.0f);
    if (!isnan(m.pbPct)) adj += (m.pbPct <= 20) ? 4.0f : ((m.pbPct >= 80) ? -4.0f : 0.0f);
    return clampS(score + adj);
}

// -------------------------------------------------------- 赛道景气 ---
// Python 的命中规则：行业板块命中 +3 分，概念命中 +0；同一词以行业为准
// （对应原文的 elif）。命中词数 >=6 加 3 分，>=3 加 1.5 分，收敛避免全顶格。
// 有行业但一条都没命中 -> 55 分；连行业都没有 -> 缺失
static inline float scoreTheme(const char *industry, const char *concepts) {
    bool hasIndustry = industry && industry[0];
    int hits = 0;
    float best = -1;

    for (int i = 0; i < THEME_KW_N; i++) {
        const char *kw = THEME_KW[i].kw;
        float sc;
        if (hasIndustry && strstr(industry, kw)) {
            sc = THEME_KW[i].score + 3.0f;
        } else if (concepts && concepts[0] && strstr(concepts, kw)) {
            sc = (float)THEME_KW[i].score;
        } else {
            continue;
        }
        hits++;
        if (sc > best) best = sc;
    }

    if (hits == 0) return hasIndustry ? 55.0f : NAN;

    float bonus = (hits >= 6) ? 3.0f : ((hits >= 3) ? 1.5f : 0.0f);
    float v = best + bonus;
    return (v > 100) ? 100.0f : v;
}

// ------------------------------------------------------------ 综合 ---
static const float W_GROWTH = 0.22f, W_PROFIT = 0.15f, W_QUALITY = 0.13f;
static const float W_VALUE = 0.15f, W_MOMENTUM = 0.20f, W_THEME = 0.15f;

struct DimScores {
    float growth = NAN, profit = NAN, quality = NAN, valuation = NAN;
    float momentum = NAN, theme = NAN, total = NAN;
};

static inline DimScores scoreAll(const Metrics &m, const KStats &st, float rel60,
                                 const char *industry, const char *concepts) {
    DimScores d;
    d.growth    = scoreGrowth(m);
    d.profit    = scoreProfit(m);
    d.quality   = scoreQuality(m);
    d.valuation = scoreValuation(m);
    d.momentum  = scoreMomentum(st, rel60);
    d.theme     = scoreTheme(industry, concepts);

    float parts[6] = {d.growth, d.profit, d.quality, d.valuation, d.momentum, d.theme};
    float wts[6]   = {W_GROWTH, W_PROFIT, W_QUALITY, W_VALUE, W_MOMENTUM, W_THEME};
    float total = wavgS(parts, wts, 6);
    d.total = isnan(total) ? 50.0f : clampS(total);
    return d;
}

// 分位图：把一组 PE/PB 映射成 0-100 分位，样本 <5 时不分位（与 Python 一致）
// 分位：在给定样本内按值升序给 0-100。
// exclude 用来把"不参与选股"的标的（指数）挡在外面 —— 指数的 PE/PB
// 是市场整体水平，混进来会把个股的位次整体推高，估值修正就会误判。
static inline void pctileOf(const float *vals, int n, float *out,
                            const bool *exclude = nullptr) {
    for (int i = 0; i < n; i++) out[i] = NAN;
    // 256 = WATCH_MAX。以前写死 128，池子扩到 200 只时后 72 只会拿不到分位，
    // 估值修正直接失效 —— 这种"只在扩池后才出现"的问题最难查。
    int idx[256];
    int cnt = 0;
    for (int i = 0; i < n && cnt < 256; i++) {
        if (exclude && exclude[i]) continue;
        if (!isnan(vals[i]) && vals[i] > 0) idx[cnt++] = i;
    }
    if (cnt < 5) return;
    // 按值升序（样本最多 128，插入排序足够）
    for (int i = 1; i < cnt; i++) {
        int k = idx[i], j = i - 1;
        while (j >= 0 && vals[idx[j]] > vals[k]) { idx[j + 1] = idx[j]; j--; }
        idx[j + 1] = k;
    }
    for (int i = 0; i < cnt; i++) {
        out[idx[i]] = (float)i / (float)(cnt - 1) * 100.0f;
    }
}
