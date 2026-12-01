#pragma once
// ============================================================
// 中文点阵渲染
//   - 数据源给的是 GBK 字节，字库也按 GBK 码索引，全程不做编码转换
//   - 字模驻 Flash（const），按需读，不占 RAM
//   - ASCII 走 LovyanGFX 内置字体，宽度 6px，与 12px 汉字混排
// ============================================================
#include <Arduino.h>
#include "lgfx.h"
#include "gb2312_glyphs.h"

// 二分查找字形下标
static inline int glyphIndex(uint16_t code) {
    int lo = 0, hi = GLYPH_N - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        uint16_t c = GLYPH_CODE[mid];
        if (c == code) return mid;
        if (c < code) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

// 文本像素宽度（GBK 字节串）
static inline int cnWidth(const char *s) {
    int w = 0;
    while (s && *s) {
        if ((uint8_t)*s < 0x80) { w += 6; s++; }
        else { w += GLYPH_W; s += 2; }
    }
    return w;
}

// 在 (x,y) 画一行 GBK 文本，y 为字模顶部
static inline void drawCN(LGFX &g, int x, int y, const char *s,
                          uint16_t fg, uint16_t bg) {
    while (s && *s) {
        uint8_t b1 = (uint8_t)*s;
        if (b1 < 0x80) {                       // ASCII
            g.fillRect(x, y, 6, GLYPH_H, bg);
            g.setTextSize(1);
            g.setTextColor(fg, bg);
            g.setCursor(x, y + 2);
            g.write(b1);
            s++;
            x += 6;
            continue;
        }
        uint8_t b2 = (uint8_t)s[1];
        if (!b2) break;
        uint16_t code = ((uint16_t)b1 << 8) | b2;
        int idx = glyphIndex(code);
        if (idx < 0) {
            g.fillRect(x, y, GLYPH_W, GLYPH_H, bg);   // 缺字：留白
        } else {
            const uint16_t *rows = GLYPH_ROWS[idx];
            for (int r = 0; r < GLYPH_H; r++) {
                uint16_t bits = rows[r];
                g.drawFastHLine(x, y + r, GLYPH_W, bg);
                if (!bits) continue;
                int run = -1;
                for (int c = 0; c < GLYPH_W; c++) {
                    bool on = (bits >> (15 - c)) & 1;
                    if (on) {
                        if (run < 0) run = c;
                    } else if (run >= 0) {
                        g.drawFastHLine(x + run, y + r, c - run, fg);
                        run = -1;
                    }
                }
                if (run >= 0) g.drawFastHLine(x + run, y + r, GLYPH_W - run, fg);
            }
        }
        s += 2;
        x += GLYPH_W;
    }
}

// 只截取前 n 个汉字绘制（超长名称省略）
static inline void drawCNn(LGFX &g, int x, int y, const char *s, int n,
                           uint16_t fg, uint16_t bg) {
    char buf[32];
    int i = 0, k = 0;
    while (s[i] && k < n && i < (int)sizeof(buf) - 2) {
        if ((uint8_t)s[i] < 0x80) {
            buf[i] = s[i];
            i++;
        } else {
            if (!s[i + 1]) break;
            buf[i] = s[i];
            buf[i + 1] = s[i + 1];
            i += 2;
            k++;
        }
    }
    buf[i] = 0;
    drawCN(g, x, y, buf, fg, bg);
}
