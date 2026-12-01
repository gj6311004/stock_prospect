#pragma once
// ============================================================
// 日 K 线页（viewMode == 2）
//
// 版面（320×240）：
//   0..21    标题栏   名称 + 代码 | 60天 25-09~26-12
//   22..56   现价     32px 大字 + 涨跌
//   60..188  K 线区   蜡烛 / 折线 + MA5/20/60 + 5 档价格刻度
//   190..206 MA 数值
//   208..222 区间统计 60日 / 回撤 / 年初至今
//   224..239 页脚     按键提示
//
// 区间按自然日算：30 / 60 / 120 / 365 天。
// 一年约 243 个交易日，320 根缓存够用；30 天只剩约 21 根，所以
// 短档位的间距反而更大，蜡烛更宽。
//
// 自适应：间距 ≥3px 画蜡烛，否则（120/365 档）改画收盘折线。
// ============================================================
#include <Arduino.h>
#include <math.h>
#include "lgfx.h"
#include "kline.h"

struct KPal {
    uint16_t bar, dim, up, down, flat, warn;
};

// 价格刻度取整：把一段区间切成好看的一格（1 / 2 / 2.5 / 5 × 10^n）
static inline float kNiceStep(float raw) {
    if (!(raw > 0.0f)) return 1.0f;
    float mag = powf(10.0f, floorf(log10f(raw)));
    float m = raw / mag;
    float pick = (m <= 1.0f) ? 1.0f
               : (m <= 2.0f) ? 2.0f
               : (m <= 2.5f) ? 2.5f
               : (m <= 5.0f) ? 5.0f : 10.0f;
    return pick * mag;
}

// days: 30 / 60 / 120 / 365（自然日，不足则用全部）
static void klineDraw(LGFX &lcd, const KBars &b,
                      const char *name, const char *code,
                      float px, float pct, float ret60, float dd, float ytd,
                      int idx, int total, int days, const KPal &P)
{
    const int X0 = 4, X1 = 270, Y0 = 60, Y1 = 188;

    lcd.fillRect(0, 0, 320, 240, TFT_BLACK);

    // ---- 标题栏 ----
    lcd.fillRect(0, 0, 320, 22, P.bar);
    lcd.setTextColor(TFT_WHITE, P.bar);
    lcd.drawString(name, 8, 3, &fonts::efontCN_16);
    int nameW = lcd.textWidth(name, &fonts::efontCN_16);
    lcd.setTextColor(P.dim, P.bar);
    lcd.drawString(code, 8 + nameW + 6, 3, &fonts::efontCN_16);

    char buf[48];
    int start = kStartForDays(b, days);
    int cnt = (b.n > start) ? b.n - start : 0;
    if (b.n > 0 && b.mon[start] && b.mon[b.n - 1]) {
        snprintf(buf, sizeof(buf), "%d天 %02d-%02d~%02d-%02d",
                 days, b.year[start], b.mon[start], b.year[b.n - 1], b.mon[b.n - 1]);
    } else {
        snprintf(buf, sizeof(buf), "%d天", days);
    }
    lcd.setTextColor(P.dim, P.bar);
    lcd.drawRightString(buf, 312, 3, &fonts::efontCN_16);

    // ---- 现价（32px 大字） ----
    if (isnan(px)) {
        lcd.setTextColor(P.dim, TFT_BLACK);
        lcd.drawString("--", 6, 22, &fonts::efontCN_16);
    } else {
        uint16_t col = (pct > 0.0005f) ? P.up : (pct < -0.0005f ? P.down : P.flat);
        snprintf(buf, sizeof(buf), "%.2f", px);
        lcd.setTextSize(2);
        lcd.setTextColor(col, TFT_BLACK);
        lcd.drawString(buf, 4, 22, &fonts::efontCN_16);
        lcd.setTextSize(1);

        if (!isnan(pct)) {
            snprintf(buf, sizeof(buf), "%+.2f%%", pct);
            lcd.setTextColor(col, TFT_BLACK);
            lcd.drawRightString(buf, 312, 36, &fonts::efontCN_16);
        }
    }

    // ---- 数据不足：说清楚，别画个空框 ----
    if (cnt < 10) {
        lcd.setTextColor(P.warn, TFT_BLACK);
        lcd.drawString("K线数据不足", 92, 110, &fonts::efontCN_16);
        snprintf(buf, sizeof(buf), "%d/%d", idx + 1, total);
        lcd.setTextColor(P.dim, TFT_BLACK);
        lcd.drawRightString(buf, 312, 224, &fonts::efontCN_16);
        return;
    }

    // ---- 价格轴：取窗口内高低，向外留 6% 余量，再取整 ----
    float hi = b.high[start], lo = b.low[start];
    for (int i = start; i < b.n; i++) {
        if (b.high[i] > hi) hi = b.high[i];
        if (b.low[i] < lo)  lo = b.low[i];
    }
    if (!(hi > lo)) { hi = lo + (lo > 0 ? lo * 0.02f : 1.0f); }
    float pad = (hi - lo) * 0.06f;
    float step = kNiceStep((hi - lo + 2 * pad) / 4.0f);
    float aLo = floorf((lo - pad) / step) * step;
    float aHi = ceilf((hi + pad) / step) * step;
    if (aHi <= aLo) aHi = aLo + step;

    float k = (float)(Y1 - Y0) / (aHi - aLo);
    auto yOf = [&](float v) -> int {
        int y = Y1 - (int)((v - aLo) * k);
        if (y < Y0) y = Y0;
        if (y > Y1) y = Y1;
        return y;
    };

    // ---- 横向网格 + 价格刻度 ----
    // 小数位跟着步长走：步长 2.5 时若只取整会画出 75 / 78 / 80 这种不等的刻度
    int dec;
    if (step >= 1.0f)      dec = (fabsf(step - roundf(step)) < 0.001f) ? 0 : 1;
    else if (step >= 0.1f) dec = 1;
    else                   dec = 2;
    uint16_t gridC = lcd.color565(34, 34, 38);
    for (float v = aLo; v <= aHi + step * 0.01f; v += step) {
        int y = yOf(v);
        lcd.drawFastHLine(X0, y, X1 - X0, gridC);
        snprintf(buf, sizeof(buf), "%.*f", dec, v);
        lcd.setTextColor(P.dim, TFT_BLACK);
        lcd.drawString(buf, X1 + 4, y - 8, &fonts::efontCN_16);
    }

    // ---- 蜡烛 / 折线 ----
    float pitch = (float)(X1 - X0) / (float)cnt;
    bool asCandle = (pitch >= 3.0f);
    auto xOf = [&](int i) -> int { return X0 + (int)((i + 0.5f) * pitch); };

    if (asCandle) {
        // 实体宽度：60 根时 pitch=4.43 → 3px（2px 看着像头发丝，3px 才看得出阴阳）
        int bw = (int)(pitch * 0.72f + 0.5f);
        if (bw < 2) bw = 2;
        for (int i = 0; i < cnt; i++) {
            int j = start + i;
            float o = b.open[j], h = b.high[j], l = b.low[j], c = b.close[j];
            uint16_t col = (c >= o) ? P.up : P.down;
            int x = xOf(i);
            // 影线始终包住实体：即使数据源把高/低写反或缺失，也只是少一截，不会退化成 1px 点
            int yh = yOf(fmaxf(h, fmaxf(o, c)));
            int yl = yOf(fminf(l, fminf(o, c)));
            lcd.drawFastVLine(x, yh, (yl > yh ? yl - yh : 1), col);

            int yt = yOf(fmaxf(o, c)), yb = yOf(fminf(o, c));
            int hh = yb - yt + 1;
            if (hh < 1) hh = 1;               // 十字星也要留 1px，不然看不见
            lcd.fillRect(x - bw / 2, yt, bw, hh, col);
        }
    } else {
        for (int i = 1; i < cnt; i++) {
            lcd.drawLine(xOf(i - 1), yOf(b.close[start + i - 1]),
                         xOf(i), yOf(b.close[start + i]), P.flat);
        }
    }

    // ---- 均线（分段画，数据不足的前段留空） ----
    auto drawMA = [&](int n, uint16_t col) {
        if (b.n < n) return;
        int pxc = -1, pyc = 0;
        for (int i = 0; i < cnt; i++) {
            int j = start + i;
            if (j + 1 < n) { pxc = -1; continue; }
            float s = 0;
            for (int q = j - n + 1; q <= j; q++) s += b.close[q];
            int y = yOf(s / (float)n);
            int x = xOf(i);
            if (pxc >= 0) lcd.drawLine(pxc, pyc, x, y, col);
            pxc = x; pyc = y;
        }
    };
    drawMA(5,  P.warn);
    drawMA(20, lcd.color565(133, 183, 235));
    drawMA(60, lcd.color565(176, 174, 166));

    // ---- 最新价虚线 ----
    {
        uint16_t col = (pct > 0.0005f) ? P.up : (pct < -0.0005f ? P.down : P.flat);
        int y = yOf(b.close[b.n - 1]);
        for (int x = X0; x < X1; x += 7) {
            lcd.drawFastHLine(x, y, 4, col);
        }
    }

    // ---- MA 数值行 ----
    auto maTail = [&](int n) -> float {
        if (b.n < n) return NAN;
        float s = 0;
        for (int q = b.n - n; q < b.n; q++) s += b.close[q];
        return s / (float)n;
    };
    struct { int n; uint16_t col; } mas[3] = {
        {5, P.warn}, {20, lcd.color565(133, 183, 235)}, {60, lcd.color565(176, 174, 166)}
    };
    for (int m = 0; m < 3; m++) {
        float v = maTail(mas[m].n);
        int x = 8 + m * 104;
        snprintf(buf, sizeof(buf), "MA%d", mas[m].n);
        lcd.setTextColor(mas[m].col, TFT_BLACK);
        lcd.drawString(buf, x, 190, &fonts::efontCN_16);
        if (isnan(v)) snprintf(buf, sizeof(buf), "--");
        else          snprintf(buf, sizeof(buf), "%.1f", v);
        lcd.drawString(buf, x + 40, 190, &fonts::efontCN_16);
    }

    // ---- 区间统计 ----
    // 新股没有上一年基准时 ytd 是 NaN，要显示 "--"，
    // 打成 "年+0%" 会让人以为年初至今没涨没跌。
    {
        char s60[12] = "--", sdd[12] = "--", sy[12] = "--";
        if (!isnan(ret60)) snprintf(s60, sizeof(s60), "%+.0f%%", ret60);
        if (!isnan(dd))    snprintf(sdd, sizeof(sdd), "%.0f%%", dd);
        if (!isnan(ytd))   snprintf(sy,  sizeof(sy),  "%+.0f%%", ytd);
        snprintf(buf, sizeof(buf), "60日%s 回撤%s 年%s", s60, sdd, sy);
    }
    lcd.setTextColor(P.dim, TFT_BLACK);
    lcd.drawString(buf, 8, 208, &fonts::efontCN_16);

    // ---- 页脚 ----
    lcd.drawFastHLine(0, 222, 320, lcd.color565(34, 34, 38));
    lcd.setTextColor(P.dim, TFT_BLACK);
    {
        // 折线档位顺带说明换股是"短按"，别让人以为长按没生效
        const char *hint = asCandle ? "K1/K2换股 长按K1/K2切区间"
                                    : "K1/K2换股 长按K1/K2切区间(线)";
        lcd.drawString(hint, 6, 224, &fonts::efontCN_16);
    }
    snprintf(buf, sizeof(buf), "%d/%d", idx + 1, total);
    lcd.drawRightString(buf, 312, 224, &fonts::efontCN_16);
}
