#pragma once
// ============================================================
// GBK ⇄ UTF-8 文本工具
//   - 行情接口（腾讯/新浪/东财）返回的股票名是 GBK
//   - 屏上字体 fonts::efontCN_16 按 Unicode 索引
//   - 在解析入口转一次 UTF-8，之后全链路只认 UTF-8，
//     直接喂 lcd.drawString()，不再自己做点阵
// ============================================================
#include <Arduino.h>
#include "gbk2uni.h"

// GBK 双字节 -> Unicode 码位，未定义返回 0
static inline uint16_t gbkCharToUni(uint8_t b1, uint8_t b2) {
    int r = (int)b1 - GBK2UNI_ROW0;
    if (r < 0 || r >= GBK2UNI_ROWS) return 0;
    int c = (int)b2 - GBK2UNI_COL0;
    if (c < 0 || c >= GBK2UNI_COLS) return 0;
    return GBK2UNI[r][c];
}

// Unicode -> UTF-8 字节数（BMP 内最多 3 字节）
static inline int utf8Put(uint16_t cp, char *d) {
    if (cp < 0x80) {
        d[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        d[0] = (char)(0xC0 | (cp >> 6));
        d[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    d[0] = (char)(0xE0 | (cp >> 12));
    d[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    d[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

// 把 GBK 字节串转 UTF-8，最多保留 maxChars 个字符（汉字/ASCII 各算一个）
// 返回写入的字节数（不含结尾 0）；maxChars 截断不会切半个汉字
static inline int gbkToUtf8(const char *src, int srcLen, char *dst, int cap,
                            int maxChars) {
    int n = 0, chars = 0;
    for (int i = 0; i < srcLen && chars < maxChars;) {
        uint8_t b1 = (uint8_t)src[i];
        uint16_t cp;
        int used;
        if (b1 < 0x80) {
            cp = b1;
            used = 1;
        } else {
            if (i + 1 >= srcLen) break;
            cp = gbkCharToUni(b1, (uint8_t)src[i + 1]);
            used = 2;
            if (!cp) cp = '?';       // 表里没有的码位，显示问号而不是花屏
        }
        char tmp[4];
        int k = utf8Put(cp, tmp);
        if (n + k >= cap) break;
        memcpy(dst + n, tmp, k);
        n += k;
        i += used;
        chars++;
    }
    dst[n] = 0;
    return n;
}

static inline int gbkToUtf8(const String &s, char *dst, int cap, int maxChars) {
    return gbkToUtf8(s.c_str(), (int)s.length(), dst, cap, maxChars);
}

// UTF-8 字符数（用于排版估算，不解析组合字符）
static inline int utf8Len(const char *s) {
    int n = 0;
    while (s && *s) {
        uint8_t c = (uint8_t)*s;
        if (c < 0x80) s += 1;
        else if ((c & 0xE0) == 0xC0) s += 2;
        else if ((c & 0xF0) == 0xE0) s += 3;
        else s += 4;
        n++;
    }
    return n;
}
