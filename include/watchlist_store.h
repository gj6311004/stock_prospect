#pragma once
// ============================================================
// 运行时标的池
//
// 以前标的池是编译期常量（watchlist.h 里的 WATCH[]），改一只股票就得
// 重新编译、重新烧录。现在改成运行时读 LittleFS 的 /watchlist.txt：
//   · 网页上可以直接加、删，改完立刻落盘，掉电不丢
//   · 首次开机（或文件被写坏）时用 watchlist.h 里的内置默认表初始化一次
//
// 文件格式：每行 "名称 代码"，例如
//   中科曙光 sh603019
//   寒武纪    sh688256          ← 名字里有空格也行，按最后一个空格切
//   sz300750                    ← 只有代码也认，名字留空，刷新时会自动补
// 用 UTF-8 存，所以名字能直接写中文，不用像行情接口那样做 GBK 转换。
//
// 容量：WATCH_MAX 256 只。文件本身约 30 字节/只，200 只 ≈ 6KB，
// 放在 9.9MB 的 LittleFS 里连零头都算不上；K 线缓存 6KB/只 × 200 = 1.2MB，
// 也远没到需要动分区的地步。所以 nvs 那 20KB 不用碰。
// ============================================================
#include <Arduino.h>
#include <LittleFS.h>
#include "watchlist.h"          // WATCH_DEFAULT_SYM / WATCH_DEFAULT_NAME

#define WATCH_MAX   256
#define WATCH_PATH  "/watchlist.txt"
#define WATCH_TMP   "/watchlist.tmp"

// 运行时的实际只数。用宏把老的 WATCH_N 全接过来，
// 这样 main.cpp 里几百处循环不用逐个改。
static int  gWatchN = 0;
#define WATCH_N gWatchN

static char WATCH[WATCH_MAX][10];      // "sh600893"，2.5KB
static char WNAME[WATCH_MAX][36];      // UTF-8，够放 12 个汉字，9KB

// 指数（sh000xxx 上证系列 / sz399xxx 深证系列）。
// 注意 sz000977 这类是深市个股，不能只看 "000"，得连市场前缀一起判。
static inline bool isIndexSym(const char *s) {
    return (s[0] == 's' && s[1] == 'h' && s[2] == '0' && s[3] == '0' && s[4] == '0')
        || (s[0] == 's' && s[1] == 'z' && s[2] == '3' && s[3] == '9' && s[4] == '9');
}

static inline bool watchSymOk(const char *s) {
    if (!s || strlen(s) != 8) return false;
    bool mkt = (s[0] == 's' && (s[1] == 'h' || s[1] == 'z'))
            || (s[0] == 'b' && s[1] == 'j');
    if (!mkt) return false;
    for (int i = 2; i < 8; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return true;
}

// 6 位数字 → 带市场前缀的符号。
//   60x/68x/9xx 沪市   00x/30x 深市   43x/83x/87x/92x 北交所
static inline bool watchMakeSym(const char *code, char *out, size_t cap) {
    if (!code) return false;
    size_t n = strlen(code);
    if (n != 6) return false;
    for (size_t i = 0; i < n; i++) {
        if (code[i] < '0' || code[i] > '9') return false;
    }
    const char *pfx;
    switch (code[0]) {
        case '6': case '9': pfx = "sh"; break;
        case '0': case '3': pfx = "sz"; break;
        case '4': case '8': pfx = "bj"; break;
        default: return false;
    }
    if (cap < 9) return false;
    snprintf(out, cap, "%s%s", pfx, code);
    return true;
}

// 把 "600893" 或 "sh600893" / "SH600893" 统一成小写符号
static inline bool watchNormalize(const char *in, char *out, size_t cap) {
    if (!in) return false;
    char tmp[16];
    size_t n = strlen(in);
    if (n >= sizeof(tmp)) return false;
    for (size_t i = 0; i <= n; i++) {
        char c = in[i];
        tmp[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    if (strlen(tmp) == 6) return watchMakeSym(tmp, out, cap);
    if (!watchSymOk(tmp)) return false;
    snprintf(out, cap, "%s", tmp);
    return true;
}

static inline int watchFind(const char *sym) {
    for (int i = 0; i < gWatchN; i++) {
        if (strcmp(WATCH[i], sym) == 0) return i;
    }
    return -1;
}

// 名字按 UTF-8 字符边界截断，别切出半个汉字（会显示成乱码方块）
static inline void watchSetName(int i, const char *nm) {
    if (!nm) { WNAME[i][0] = 0; return; }
    size_t cap = sizeof(WNAME[0]) - 1;
    size_t n = strlen(nm);
    if (n <= cap) {
        memcpy(WNAME[i], nm, n + 1);
        return;
    }
    size_t k = cap;
    while (k > 0 && ((unsigned char)nm[k] & 0xC0) == 0x80) k--;
    memcpy(WNAME[i], nm, k);
    WNAME[i][k] = 0;
}

static inline void watchSetSym(int i, const char *sym) {
    snprintf(WATCH[i], sizeof(WATCH[0]), "%s", sym);
}

// ---------------------------------------------------------------- 存盘 ---
// 先写 /watchlist.tmp，读回来核对行数，再替换正式文件。
// 直接覆盖写，万一写到一半掉电，整池就没了 —— 用户得重新加 200 只。
static inline bool watchSave() {
    File f = LittleFS.open(WATCH_TMP, "w");
    if (!f) return false;
    for (int i = 0; i < gWatchN; i++) {
        if (WNAME[i][0]) f.printf("%s %s\n", WNAME[i], WATCH[i]);
        else             f.printf("%s\n", WATCH[i]);
    }
    f.close();

    File chk = LittleFS.open(WATCH_TMP, "r");
    if (!chk) return false;
    int lines = 0;
    while (chk.available()) {
        String ln = chk.readStringUntil('\n');
        ln.trim();
        if (ln.length()) lines++;
    }
    chk.close();
    if (lines != gWatchN) {
        LittleFS.remove(WATCH_TMP);
        return false;
    }

    if (LittleFS.exists(WATCH_PATH)) LittleFS.remove(WATCH_PATH);
    return LittleFS.rename(WATCH_TMP, WATCH_PATH);
}

// ---------------------------------------------------------------- 读取 ---
static inline void watchAppend(const char *sym, const char *name) {
    if (gWatchN >= WATCH_MAX) return;
    watchSetSym(gWatchN, sym);
    watchSetName(gWatchN, name);
    gWatchN++;
}

// 返回 true 表示池子可用（至少有一只）
static inline bool watchLoad() {
    gWatchN = 0;
    bool dirty = false;

    File f = LittleFS.open(WATCH_PATH, "r");
    if (f) {
        while (f.available() && gWatchN < WATCH_MAX) {
            String ln = f.readStringUntil('\n');
            ln.trim();
            if (!ln.length() || ln[0] == '#') continue;

            int sp = ln.lastIndexOf(' ');
            String sym = (sp > 0) ? ln.substring(sp + 1) : ln;
            String nm  = (sp > 0) ? ln.substring(0, sp) : String();
            sym.toLowerCase();

            if (!watchSymOk(sym.c_str())) continue;
            // 老固件里混进来的四个指数，这里顺手清掉
            if (isIndexSym(sym.c_str())) { dirty = true; continue; }
            if (watchFind(sym.c_str()) >= 0) { dirty = true; continue; }

            watchAppend(sym.c_str(), nm.length() ? nm.c_str() : nullptr);
        }
        f.close();
    }

    if (gWatchN == 0) {
        // 文件不存在 / 全读不出来：用内置默认表起个头
        for (int i = 0; i < WATCH_DEFAULT_N; i++) {
            watchAppend(WATCH_DEFAULT_SYM[i], WATCH_DEFAULT_NAME[i]);
        }
        dirty = true;
    }
    if (dirty) watchSave();

    Serial.printf("[watch] %d 只 %s\n", gWatchN, dirty ? "(已重写文件)" : "");
    return gWatchN > 0;
}

// ---------------------------------------------------------------- 增删 ---
enum { WADD_OK = 0, WADD_DUP, WADD_BAD, WADD_FULL, WADD_IO };

static inline int watchAdd(const char *in, const char *name) {
    char sym[10];
    if (!watchNormalize(in, sym, sizeof(sym))) return WADD_BAD;
    if (isIndexSym(sym)) return WADD_BAD;          // 指数不参与打分
    if (watchFind(sym) >= 0) return WADD_DUP;
    if (gWatchN >= WATCH_MAX) return WADD_FULL;

    watchAppend(sym, name);
    if (!watchSave()) {
        gWatchN--;                                  // 没落盘就当没加过
        return WADD_IO;
    }
    return WADD_OK;
}

static inline bool watchDel(int idx) {
    if (idx < 0 || idx >= gWatchN) return false;
    for (int i = idx; i < gWatchN - 1; i++) {
        memcpy(WATCH[i], WATCH[i + 1], sizeof(WATCH[0]));
        memcpy(WNAME[i], WNAME[i + 1], sizeof(WNAME[0]));
    }
    gWatchN--;
    return watchSave();
}

// 刷新时从行情里学到真名，回填到池子里（只改名字，不写盘太频繁）
static inline bool watchFixName(int idx, const char *nm) {
    if (idx < 0 || idx >= gWatchN || !nm || !nm[0]) return false;
    if (strcmp(WNAME[idx], nm) == 0) return false;
    watchSetName(idx, nm);
    return true;
}
