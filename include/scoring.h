#pragma once
// ============================================================
// 打分原语 —— 与 stock_prospect.py 逐行对齐
//   lerpS : 分段线性映射
//   wavgS : 加权平均，缺失维度自动剔除并归一化权重
// ============================================================
#include <math.h>
#include "kline.h"

struct P2 { float x, y; };

static inline float lerpS(float x, const P2 *p, int n) {
    if (isnan(x)) return NAN;
    if (x <= p[0].x) return p[0].y;
    if (x >= p[n - 1].x) return p[n - 1].y;
    for (int i = 0; i < n - 1; i++) {
        if (x >= p[i].x && x <= p[i + 1].x) {
            float t = (x - p[i].x) / (p[i + 1].x - p[i].x);
            return p[i].y + t * (p[i + 1].y - p[i].y);
        }
    }
    return p[n - 1].y;
}

static inline float wavgS(const float *s, const float *w, int n) {
    float tot = 0, tw = 0;
    for (int i = 0; i < n; i++) {
        if (isnan(s[i]) || w[i] <= 0) continue;
        tot += s[i] * w[i];
        tw += w[i];
    }
    return (tw == 0) ? NAN : tot / tw;
}

static inline float clampS(float v, float lo = 0.0f, float hi = 100.0f) {
    if (isnan(v)) return v;
    return v < lo ? lo : (v > hi ? hi : v);
}

// ------------------------------------------------------------ 趋势动量 ---
// 均线结构 30% + 60日涨幅 25% + 年初至今 25% + 回撤 20%，
// 再按相对沪深300的强弱做 ±2/±4 修正。
static inline float scoreMomentum(const KStats &st, float rel60) {
    int hits = 0;
    if (!isnan(st.ma20) && st.px > st.ma20) hits++;
    if (!isnan(st.ma60) && st.px > st.ma60) hits++;
    if (!isnan(st.ma120) && st.px > st.ma120) hits++;

    static const float HIT[4] = {20.0f, 42.0f, 68.0f, 88.0f};
    float s_ma = HIT[hits];
    if (hits == 3 && !isnan(st.ma20) && !isnan(st.ma60) && st.ma20 > st.ma60) {
        s_ma = 94.0f;
    }

    static const P2 R60[] = {{-40, 5}, {-25, 20}, {-10, 38}, {0, 50},
                             {10, 62}, {25, 78}, {50, 90}, {100, 97}};
    static const P2 YTD[] = {{-40, 5}, {-20, 22}, {-5, 40}, {0, 50},
                             {10, 62}, {25, 78}, {50, 90}, {120, 97}};
    static const P2 DD[]  = {{-70, 15}, {-50, 35}, {-35, 52}, {-25, 66},
                             {-15, 80}, {-8, 90}, {-3, 95}};

    float s_r60 = lerpS(st.ret60, R60, 8);
    float s_ytd = lerpS(st.ytd, YTD, 8);
    float s_dd  = lerpS(st.dd, DD, 7);

    float parts[4] = {s_ma, s_r60, s_ytd, s_dd};
    float wts[4]   = {0.30f, 0.25f, 0.25f, 0.20f};
    float score = wavgS(parts, wts, 4);

    if (!isnan(score) && !isnan(rel60)) {
        if (rel60 > 20)       score += 4;
        else if (rel60 > 8)   score += 2;
        else if (rel60 < -20) score -= 4;
        else if (rel60 < -8)  score -= 2;
        score = clampS(score);
    }
    return score;
}

// 评级分档（与 Python 版 GRADES 一致）
static inline const char *gradeOf(float s) {
    if (isnan(s)) return "—";
    if (s >= 82) return "A";
    if (s >= 70) return "B+";
    if (s >= 60) return "B";
    if (s >= 50) return "C";
    return "D";
}
