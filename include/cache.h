#pragma once
// ============================================================
// 本地缓存（LittleFS，8.9MB 可用）
//
// 为什么需要：
//   东财三个接口 58 只 = 174 次 HTTP，占一次全量刷新的 3/4 时间，
//   而财报按季度才变一次。按天缓存后，当日第二次刷新只需 1 次快照请求。
//
// 缓存什么 / 不缓存什么：
//   缓存 —— 财务事实（同比/利润率/负债/ROE/CAGR）、行业与概念标签、
//           东财原始 PEG_CAR、目标价。这些不随行情变。
//   不缓存 —— PE/PB/现价/涨跌幅。这些必须取实时快照，否则估值维度会失真。
//
// 失效策略：
//   - 日期取 NTP（CST-8）。取不到时间时 todayKey()=0，缓存全部失效，
//     退化成 M2 的行为 —— 宁可慢，不可用错数据。
//   - K 线在交易时段内强制重抓（当日那根还在变），收盘后按天复用。
//   - 财务数据整天有效，不论是否在交易时段。
//
// 网络失败时的兜底：用前一天的缓存继续算，界面标 * 提示。
// ============================================================
#include <Arduino.h>
#include <LittleFS.h>
#include <stddef.h>
#include <time.h>

#include "em_fin.h"
#include "kline.h"

#define CACHE_MAGIC 0x534B4331u     // "SKC1"
#define CACHE_VER   1               // 财务事实记录
// K 线单独一个版本号：字段或口径一变，旧文件就不能用，
// 只让 K 线失效重抓（58 次 ≈ 30 秒），财务缓存不受牵连。
// v3：加了 day，为了"365 天"档按自然日截窗口。
// v4：K 线改成前复权（东财 fqt=1）。旧缓存是不复权，除权股会算出假跌幅，
//     必须整体作废重抓，否则要等到明天才会自己换过来。
// v5：主源换回新浪（东财限流会挂起，太慢），前复权改由新浪 qfq.js 因子换算。
//     v4 那一版若东财失败过，盘里可能混着不复权的记录，所以再清一次。
#define KLINE_VER   5

static bool gFsOk = false;

// ------------------------------------------------------------ 时钟 ---

// 返回是否拿到可信时间（>2023-11）。等待上限 8 秒，失败不阻塞开机。
static inline bool syncClock(uint32_t waitMs = 8000) {
    configTzTime("CST-8", "ntp.aliyun.com", "cn.pool.ntp.org", "ntp.tencent.com");
    uint32_t t0 = millis();
    while (millis() - t0 < waitMs) {
        if (time(nullptr) > 1700000000) return true;
        delay(100);
    }
    return time(nullptr) > 1700000000;
}

// YYYYMMDD，0 表示时间不可用
static inline uint32_t todayKey() {
    time_t now = time(nullptr);
    if (now < 1700000000) return 0;
    struct tm tmv;
    localtime_r(&now, &tmv);
    return (uint32_t)(tmv.tm_year + 1900) * 10000u +
           (uint32_t)(tmv.tm_mon + 1) * 100u + (uint32_t)tmv.tm_mday;
}

// 周一至周五 09:15–15:05（含集合竞价）。时间未知时保守返回 true（重抓）。
static inline bool inTradingSession() {
    time_t now = time(nullptr);
    if (now < 1700000000) return false;
    struct tm tmv;
    localtime_r(&now, &tmv);
    if (tmv.tm_wday == 0 || tmv.tm_wday == 6) return false;
    int hm = tmv.tm_hour * 100 + tmv.tm_min;
    return hm >= 915 && hm <= 1505;
}

// ------------------------------------------------------------ 文件头 ---

struct CacheHead {
    uint32_t magic;
    uint16_t ver;
    uint16_t rsv;
    uint32_t dayKey;
};

static inline bool cacheBegin() {
    // 第 4 个参数是分区标签。Arduino 的默认值是 "spiffs"，
    // 而本工程分区表里叫 "littlefs"，不显式传就会挂载失败。
    uint32_t t0 = millis();
    gFsOk = LittleFS.begin(true, "/littlefs", 10, "littlefs");
    if (!gFsOk) gFsOk = LittleFS.begin(false);      // 兜底：按默认标签再试一次
    Serial.printf("[cache] begin %lums\n", (unsigned long)(millis() - t0));
    if (gFsOk) {
        Serial.printf("[cache] littlefs ok, used %u/%u KB\n",
                      (unsigned)(LittleFS.usedBytes() / 1024),
                      (unsigned)(LittleFS.totalBytes() / 1024));
    } else {
        Serial.println("[cache] littlefs mount failed, running without cache");
    }
    return gFsOk;
}

// ------------------------------------------------------- 财务事实缓存 ---
// 文件名用扁平结构（/f_603019.bin），避免依赖目录自动创建的行为

static inline String finPath(const char *code) {
    String p = "/f_";
    p += code;
    p += ".bin";
    return p;
}

static inline String klinePath(const char *sym) {
    String p = "/k_";
    p += sym;
    p += ".bin";
    return p;
}

// 从标的池里删掉一只时顺手清缓存。
// 不删也不会坏，但 200 只的池子反复换股，几十个 6KB 的死文件慢慢就堆起来了。
static inline void cacheDrop(const char *code, const char *sym) {
    if (!gFsOk) return;
    LittleFS.remove(finPath(code));
    LittleFS.remove(klinePath(sym));
}

static inline bool cacheReadFin(const char *code, FinFacts &out, uint32_t &dayKey) {
    if (!gFsOk) return false;
    File f = LittleFS.open(finPath(code), "r");
    if (!f) return false;

    CacheHead h;
    bool ok = f.read((uint8_t *)&h, sizeof(h)) == sizeof(h) &&
              h.magic == CACHE_MAGIC && h.ver == CACHE_VER &&
              f.read((uint8_t *)&out, sizeof(out)) == sizeof(out);
    f.close();
    if (ok) dayKey = h.dayKey;
    return ok;
}

// 同一天已经写过就不再写，减少 flash 磨损（force=true 强制覆盖）
static inline bool cacheWriteFin(const char *code, const FinFacts &in,
                                 uint32_t dayKey, bool force = false) {
    if (!gFsOk || dayKey == 0) return false;
    String p = finPath(code);

    if (!force) {
        File f = LittleFS.open(p, "r");
        if (f) {
            CacheHead h;
            bool same = f.read((uint8_t *)&h, sizeof(h)) == sizeof(h) &&
                        h.magic == CACHE_MAGIC && h.ver == CACHE_VER &&
                        h.dayKey == dayKey;
            f.close();
            if (same) return true;
        }
    }

    File f = LittleFS.open(p, "w");
    if (!f) return false;
    CacheHead h = {CACHE_MAGIC, CACHE_VER, 0, dayKey};
    bool ok = f.write((const uint8_t *)&h, sizeof(h)) == sizeof(h) &&
              f.write((const uint8_t *)&in, sizeof(in)) == sizeof(in);
    f.close();
    return ok;
}

// -------------------------------------------------------- K 线缓存 ---
// 320 根 × (4 个价格 × 4B + 年/月/日 3B) ≈ 6.0KB / 只
//
// 顺带存一份前复权因子表：它跟 K 线的有效期不同（因子 30 天，K 线按天），
// 所以要能"K 线已经过期、因子还能用"地读出来，别一起作废。

struct KFile {
    CacheHead h;
    int32_t   n;
    float     open[KLINE_MAX];
    float     high[KLINE_MAX];
    float     low[KLINE_MAX];
    float     close[KLINE_MAX];
    uint8_t   year[KLINE_MAX];
    uint8_t   mon[KLINE_MAX];
    uint8_t   day[KLINE_MAX];
    uint32_t  facDay;                  // 因子拉取日（自 1970 的天数），0=未知
    uint8_t   facN;
    uint8_t   _pad[3];
    QfqFac    fac[QFQ_KEEP];
};

// ------------------------------------------------- 只读文件头判新鲜度 ---
// 网页要显示"下次刷新会不会命中缓存"，只需知道 dayKey。
// 完整读一份 K 线是 6.1KB × 54 = 330KB，只为看一个日期太浪费；
// 这里只读 12 字节头（因子日再 seek 一次读 4 字节）。

static inline bool cachePeekFin(const char *code, uint32_t &dayKey) {
    dayKey = 0;
    if (!gFsOk) return false;
    File f = LittleFS.open(finPath(code), "r");
    if (!f) return false;
    CacheHead h;
    bool ok = f.read((uint8_t *)&h, sizeof(h)) == sizeof(h) &&
              h.magic == CACHE_MAGIC && h.ver == CACHE_VER;
    f.close();
    if (ok) dayKey = h.dayKey;
    return ok;
}

static inline bool cachePeekKline(const char *sym, uint32_t &dayKey,
                                  uint32_t &facDay) {
    dayKey = 0;
    facDay = 0;
    if (!gFsOk) return false;
    File f = LittleFS.open(klinePath(sym), "r");
    if (!f) return false;
    CacheHead h;
    bool ok = f.read((uint8_t *)&h, sizeof(h)) == sizeof(h) &&
              h.magic == CACHE_MAGIC && h.ver == KLINE_VER;
    if (ok) {
        dayKey = h.dayKey;
        // 因子日埋在 KFile 中段，用 offsetof 取，别手算（结构体有对齐）
        if (f.seek(offsetof(KFile, facDay))) {
            uint32_t fd = 0;
            if (f.read((uint8_t *)&fd, sizeof(fd)) == sizeof(fd)) facDay = fd;
        }
    }
    f.close();
    return ok;
}

static inline bool cacheReadKline(const char *sym, KBars &out, uint32_t &dayKey,
                                  QfqSet *qfq = nullptr) {
    if (!gFsOk) return false;
    static KFile kf;                    // 6.1KB，不放 loop 栈上
    File f = LittleFS.open(klinePath(sym), "r");
    if (!f) return false;

    bool rd = f.read((uint8_t *)&kf, sizeof(kf)) == sizeof(kf) &&
              kf.h.magic == CACHE_MAGIC && kf.h.ver == KLINE_VER;
    f.close();
    if (!rd) return false;

    // 因子先给：K 线可能已经过期，因子还有效
    if (qfq) {
        qfq->n   = (kf.facN <= QFQ_KEEP) ? kf.facN : 0;
        qfq->day = kf.facDay;
        if (qfq->n > 0) memcpy(qfq->f, kf.fac, sizeof(QfqFac) * qfq->n);
    }

    if (kf.n <= 0 || kf.n > KLINE_MAX) return false;

    out.n = kf.n;
    memcpy(out.open,  kf.open,  sizeof(float) * kf.n);
    memcpy(out.high,  kf.high,  sizeof(float) * kf.n);
    memcpy(out.low,   kf.low,   sizeof(float) * kf.n);
    memcpy(out.close, kf.close, sizeof(float) * kf.n);
    memcpy(out.year,  kf.year,  kf.n);
    memcpy(out.mon,   kf.mon,   kf.n);
    memcpy(out.day,   kf.day,   kf.n);
    dayKey = kf.h.dayKey;
    return true;
}

static inline bool cacheWriteKline(const char *sym, const KBars &b,
                                   uint32_t dayKey, bool force = false) {
    if (!gFsOk || dayKey == 0 || b.n <= 0) return false;
    String p = klinePath(sym);

    if (!force) {
        File f = LittleFS.open(p, "r");
        if (f) {
            CacheHead h;
            bool same = f.read((uint8_t *)&h, sizeof(h)) == sizeof(h) &&
                        h.magic == CACHE_MAGIC && h.ver == KLINE_VER &&
                        h.dayKey == dayKey;
            f.close();
            if (same) return true;
        }
    }

    static KFile kf;
    kf.h.magic  = CACHE_MAGIC;
    kf.h.ver    = KLINE_VER;
    kf.h.rsv    = 0;
    kf.h.dayKey = dayKey;
    kf.n        = b.n;
    memcpy(kf.open,  b.open,  sizeof(float) * b.n);
    memcpy(kf.high,  b.high,  sizeof(float) * b.n);
    memcpy(kf.low,   b.low,   sizeof(float) * b.n);
    memcpy(kf.close, b.close, sizeof(float) * b.n);
    memcpy(kf.year,  b.year,  b.n);
    memcpy(kf.mon,   b.mon,   b.n);
    memcpy(kf.day,   b.day,   b.n);
    kf.facDay = gQfq.day;
    kf.facN   = (uint8_t)gQfq.n;
    memset(kf._pad, 0, sizeof(kf._pad));
    memset(kf.fac,  0, sizeof(kf.fac));
    if (gQfq.n > 0) memcpy(kf.fac, gQfq.f, sizeof(QfqFac) * gQfq.n);

    File f = LittleFS.open(p, "w");
    if (!f) return false;
    bool ok = f.write((const uint8_t *)&kf, sizeof(kf)) == sizeof(kf);
    f.close();
    return ok;
}
