// ============================================================
// ATK ESP32S3 BOX · 股票前景分析器
// ------------------------------------------------------------
// M2.1：完整六维打分 + LittleFS 日缓存
//   成长性 0.22 / 趋势动量 0.20 / 盈利能力 0.15
//   估值   0.15 / 赛道景气 0.15 / 财务质量 0.13
//
// 数据链路（全部明文 HTTP）
//   行情快照  腾讯 qt.gtimg.cn              1 次 / 全市场
//   日 K 线   新浪 -> 东财                  1 次 / 只（交易时段内才重抓）
//   财务指标  东财 F10（只取 13 字段）      1 次 / 只（按天缓存）
//   一致预期  东财 RESPREDICT（行业/概念）  1 次 / 只（按天缓存）
//   估值快照  东财 VALUEANALYSIS（PEG）     1 次 / 只（按天缓存）
//
// 中文：接口给 GBK，入口转 UTF-8，屏幕走 LovyanGFX 内置 efontCN_16
//
// 按键：K0 短按增量刷新 / K0 按住 1 秒强制重抓
//       K0 长按 3 秒 → 弹"重置配网"确认页（K1 确认 / K2 取消 / 15 秒自动取消）
//       K1 短按下页 / 按住 0.8 秒进详情（到点即进，不必松手）
//       K2 短按上页 / 长按 2 秒进日K线
//       K线页：K1/K2 换股；长按K1 区间加一档，长按K2 减一档
//              （30 → 60 → 120 → 365，K1 往后、K2 往前）
//       K0 在任意页返回
// ============================================================
#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <algorithm>

#include "lgfx.h"
#include "atk_hardware.h"
#include "wifi_portal.h"
#include "net_http.h"
#include "watchlist_store.h"       // 运行时标的池（LittleFS + 网页可增删）
#include "gbk_text.h"
#include "kline.h"
#include "kline_view.h"
#include "scoring.h"
#include "score6.h"
#include "em_fin.h"
#include "cache.h"
#include "web_admin.h"

LGFX lcd;
XL9555 atk_io;
WiFiPortal portal("ATK-BOX-Stock");
Http http;

// ---------------- 配色（涨红跌绿，A 股习惯） ----------------
static uint16_t C_BAR, C_DIM, C_UP, C_DOWN, C_FLAT, C_WARN;

#define FONT      (&fonts::efontCN_16)
#define ROWS      7           // 每页行数
#define ROW_H     24
// 表头带 30..51，表格 52..219，首尾相接不留空行
#define HEAD_Y    30
#define HEAD_H    22
#define TAB_Y     52
#define FOOT_Y    220

struct Result {
    char     name[40] = {0};      // UTF-8，最多 4 个汉字
    float    px = NAN, pct = NAN;
    float    ret60 = NAN, ytd = NAN, dd = NAN;
    DimScores dim;
    bool     ok = false;
};

// 按上限分配，实际只用前 WATCH_N 个。
// 256 × 92B ≈ 23KB，换掉的是"改一只股票就要重编译"的麻烦，划算。
static Result   res[WATCH_MAX];
static int      order[WATCH_MAX];
static int      pageIdx = 0;
static int      pageNum = 1;
static int      viewMode = 0;         // 0=排名表 1=个股详情 2=日K线
static int      detailIdx = 0;        // 指向 order[] 的名次下标
static int      klineRange = 60;      // 自然日：30 / 60 / 120 / 365
static int      klineFrom = 0;        // 0=从列表进 1=从详情进
static KBars    kbars;                // 5.7KB，K 线页专用，不进栈
static float    benchRet = NAN;
static uint32_t costMs = 0;
static int      okN = 0;

// 网页改过标的池（增/删），等这一轮请求收尾再重算。
// 直接在 HTTP 回调里 refreshAll 会把浏览器卡到超时，所以只立个旗。
static int      gNeedRefresh = 0;     // 0=无事 1=增量刷新 2=强制重抓
static bool     gNameDirty = false;   // 快照学到了真名，需要回写 watchlist.txt
// 重算期间锁住增删：refreshAll 正在遍历 WATCH[]，这时候把它搬走会越界
static bool     gBusy = false;

// ---- 缓存状态（本次刷新统计） ----
static uint32_t gDayKey = 0;          // 0 = 时间不可用，缓存全失效
static bool     gSession = false;     // 交易时段内 K 线必须重抓
static bool     gForce = false;       // 忽略缓存
static int      cacheFinN = 0;        // 财务命中当天缓存
static int      cacheKlineN = 0;      // K 线命中当天缓存
static int      staleN = 0;           // 用了过期缓存（前一天的）
static int      netKlineN = 0;        // K 线走了网络
static int      netFinN = 0;          // 财务走了网络（每只 3 次请求）
static int      netBenchN = 0;        // 基准指数走了网络
static int      snapReqN = 0;         // 快照实际发出的请求数

static StockFin sFin;                 // 复用，避免每只都在栈上开 900 字节
static FinFacts tmpFacts;             // 抓取中转，不完整时不落盘
static WebAdmin web;                  // 板载网页：全表 + CSV

// ------------------------------------------------------------ 小工具 ---

static int findWatch(const String &sym) {
    return watchFind(sym.c_str());
}

static String nthField(const String &s, int n) {
    int idx = 0, start = 0;
    int len = (int)s.length();
    for (int i = 0; i <= len; i++) {
        if (i == len || s[i] == '~') {
            if (idx == n) return s.substring(start, i);
            idx++;
            start = i + 1;
        }
    }
    return String();
}

static const char *marketOf(const char *sym) {
    if (sym[0] == 's' && sym[1] == 'h') return "SH";
    if (sym[0] == 'b' && sym[1] == 'j') return "BJ";
    return "SZ";
}

// ---------------------------------------------------------------- 绘制 ---

static void text(int x, int y, const char *s, uint16_t fg, uint16_t bg) {
    lcd.setTextColor(fg, bg);
    lcd.drawString(s, x, y, FONT);
}

// 右边界对齐（数字列用，位数不同也能靠齐）
static void textR(int xRight, int y, const char *s, uint16_t fg, uint16_t bg) {
    lcd.setTextColor(fg, bg);
    lcd.drawString(s, xRight - lcd.textWidth(s, FONT), y, FONT);
}

// 标题栏正中的时钟。NTP 没同步就整块留空，别画个 1970 出来。
// 左右都压着文字，所以只放 HH:MM（40px），居中后 x≈140，两边都宽裕。
static void drawClock(uint16_t fg, uint16_t bg) {
    time_t now = time(nullptr);
    if (now < 1700000000) return;
    struct tm tmv;
    localtime_r(&now, &tmv);
    char tb[16];
    snprintf(tb, sizeof(tb), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
    int w = lcd.textWidth(tb, FONT);
    int x = (320 - w) / 2;
    lcd.fillRect(x - 3, 3, w + 6, HEAD_Y - 6, bg);   // 先擦旧值：分钟数位宽会变
    lcd.setTextColor(fg, bg);
    lcd.drawString(tb, x, 7, FONT);
}

static void drawTitle() {
    lcd.fillRect(0, 0, 320, HEAD_Y, C_BAR);
    text(8, 7, "股票前景", TFT_WHITE, C_BAR);

    char buf[48];
    // 有缓存命中就明示，让"快"这件事可解释
    if (cacheFinN > 0) {
        snprintf(buf, sizeof(buf), "%lus 缓%d %d/%d",
                 (unsigned long)(costMs / 1000), cacheFinN, pageIdx + 1, pageNum);
    } else {
        snprintf(buf, sizeof(buf), "%lus %s %d/%d",
                 (unsigned long)(costMs / 1000),
                 http.forceHttps ? "TLS" : "HTTP", pageIdx + 1, pageNum);
    }
    textR(312, 7, buf, C_DIM, C_BAR);
    drawClock(C_DIM, C_BAR);
}

static void drawHeadRow() {
    lcd.fillRect(0, HEAD_Y, 320, HEAD_H, TFT_BLACK);
    text(24, HEAD_Y + 3, "名称", C_DIM, TFT_BLACK);
    textR(150, HEAD_Y + 3, "评分", C_DIM, TFT_BLACK);
    textR(232, HEAD_Y + 3, "涨跌", C_DIM, TFT_BLACK);
    textR(312, HEAD_Y + 3, "现价", C_DIM, TFT_BLACK);
}

static void drawRow(int r, int rank, int i) {
    int y = TAB_Y + r * ROW_H;
    int ty = y + 4;
    lcd.fillRect(0, y, 320, ROW_H, TFT_BLACK);

    const Result &q = res[i];
    char buf[24];

    snprintf(buf, sizeof(buf), "%d", rank);
    textR(20, ty, buf, C_DIM, TFT_BLACK);

    if (q.name[0]) text(24, ty, q.name, TFT_WHITE, TFT_BLACK);

    if (isnan(q.dim.total)) {
        textR(150, ty, "--", C_DIM, TFT_BLACK);
    } else {
        uint16_t col = (q.dim.total >= 70) ? C_UP : (q.dim.total >= 60 ? C_WARN : C_FLAT);
        snprintf(buf, sizeof(buf), "%.1f", q.dim.total);
        textR(150, ty, buf, col, TFT_BLACK);
    }

    if (isnan(q.pct)) {
        textR(232, ty, "--", C_DIM, TFT_BLACK);
    } else {
        uint16_t col = (q.pct > 0.0005f) ? C_UP : (q.pct < -0.0005f ? C_DOWN : C_FLAT);
        snprintf(buf, sizeof(buf), "%+.1f%%", q.pct);
        textR(232, ty, buf, col, TFT_BLACK);
    }

    if (isnan(q.px)) {
        textR(312, ty, "--", C_DIM, TFT_BLACK);
    } else {
        uint16_t col = (q.pct > 0.0005f) ? C_UP : (q.pct < -0.0005f ? C_DOWN : C_FLAT);
        snprintf(buf, sizeof(buf), "%.2f", q.px);
        textR(312, ty, buf, col, TFT_BLACK);
    }
}

static void drawTable() {
    lcd.fillRect(0, TAB_Y, 320, ROWS * ROW_H, TFT_BLACK);
    int start = pageIdx * ROWS;
    for (int r = 0; r < ROWS; r++) {
        int idx = start + r;
        if (idx >= WATCH_N) break;
        drawRow(r, idx + 1, order[idx]);
    }
}

// 一次性清掉「表头 + 表格」整块。M1 里表头填到 y=49、表格从 y=52 起，
// 中间 50-51 两行没人擦，开机时画在 y=44 的 PSRAM 那行字就留了两行残影。
static void clearBody() {
    lcd.fillRect(0, HEAD_Y, 320, FOOT_Y - HEAD_Y, TFT_BLACK);
}

static void drawFooter() {
    lcd.fillRect(0, FOOT_Y, 320, 20, TFT_BLACK);
    text(6, FOOT_Y + 2, "K0刷 K1/K2页 长K1详情 长K2线", C_DIM, TFT_BLACK);
    char buf[16];
    // 尾部 * 表示有标的是用前一天的缓存算的
    snprintf(buf, sizeof(buf), "%d/%d%s", okN, WATCH_N, staleN > 0 ? "*" : "");
    textR(312, FOOT_Y + 2, buf, staleN > 0 ? C_WARN : C_DIM, TFT_BLACK);
}

static void drawProgress(int done, const char *label) {
    lcd.fillRect(0, FOOT_Y, 320, 20, TFT_BLACK);
    char buf[24];
    snprintf(buf, sizeof(buf), "%s %d/%d", label, done, WATCH_N);
    text(6, FOOT_Y + 2, buf, C_DIM, TFT_BLACK);
    lcd.fillRect(116, FOOT_Y + 8, 196, 5, lcd.color565(40, 40, 44));
    int w = 196 * done / WATCH_N;
    if (w > 0) lcd.fillRect(116, FOOT_Y + 8, w, 5, C_BAR);
}

// 分数配色：>=70 红（好）、60-70 橙、50-60 白、<50 绿（弱）
static uint16_t scoreColor(float v) {
    if (isnan(v)) return C_DIM;
    if (v >= 70) return C_UP;
    if (v >= 60) return C_WARN;
    if (v >= 50) return C_FLAT;
    return C_DOWN;
}

// ---------------------------------------------------------------- 详情页 ---
// 布局：标题栏 0-29 / 名称行 34 / 六维 60-186（21px 行距）/ 综合 190 / 页脚 216
static const char *DIM_NAME[6] = {"成长", "盈利", "质量", "估值", "趋势", "赛道"};

static void drawDetail() {
    if (detailIdx < 0) detailIdx = 0;
    if (detailIdx >= WATCH_N) detailIdx = WATCH_N - 1;

    int i = order[detailIdx];
    const Result &q = res[i];
    char buf[48];

    lcd.fillRect(0, 0, 320, 240, TFT_BLACK);
    lcd.fillRect(0, 0, 320, HEAD_Y, C_BAR);

    snprintf(buf, sizeof(buf), "详情 %d/%d", detailIdx + 1, WATCH_N);
    text(8, 7, buf, TFT_WHITE, C_BAR);
    textR(312, 7, "K0返回", C_DIM, C_BAR);
    drawClock(C_DIM, C_BAR);

    // 名称 + 现价 + 涨跌
    text(8, 34, q.name[0] ? q.name : (WNAME[i][0] ? WNAME[i] : WATCH[i]),
         TFT_WHITE, TFT_BLACK);
    uint16_t pcol = (q.pct > 0.0005f) ? C_UP : (q.pct < -0.0005f ? C_DOWN : C_FLAT);
    if (!isnan(q.pct)) {
        snprintf(buf, sizeof(buf), "%+.1f%%", q.pct);
        textR(240, 34, buf, pcol, TFT_BLACK);
    }
    if (!isnan(q.px)) {
        snprintf(buf, sizeof(buf), "%.2f", q.px);
        textR(312, 34, buf, pcol, TFT_BLACK);
    }

    // 六维条形图
    float vals[6] = {q.dim.growth, q.dim.profit, q.dim.quality,
                     q.dim.valuation, q.dim.momentum, q.dim.theme};
    int y = 60;
    for (int d = 0; d < 6; d++) {
        float v = vals[d];
        text(8, y, DIM_NAME[d], C_DIM, TFT_BLACK);

        if (isnan(v)) {
            textR(104, y, "--", C_DIM, TFT_BLACK);
        } else {
            snprintf(buf, sizeof(buf), "%.1f", v);
            textR(104, y, buf, scoreColor(v), TFT_BLACK);
        }

        lcd.fillRect(112, y + 6, 196, 8, lcd.color565(34, 34, 38));
        if (!isnan(v)) {
            int w = (int)(196.0f * clampS(v) / 100.0f);
            if (w > 0) lcd.fillRect(112, y + 6, w, 8, scoreColor(v));
        }
        y += 21;
    }

    // 综合分 + 评级 + 名次
    text(8, 190, "综合", TFT_WHITE, TFT_BLACK);
    if (!isnan(q.dim.total)) {
        snprintf(buf, sizeof(buf), "%.1f  %s", q.dim.total, gradeOf(q.dim.total));
        textR(200, 190, buf, scoreColor(q.dim.total), TFT_BLACK);
    } else {
        textR(200, 190, "--", C_DIM, TFT_BLACK);
    }
    snprintf(buf, sizeof(buf), "第%d名", detailIdx + 1);
    textR(312, 190, buf, C_DIM, TFT_BLACK);

    // 页脚：趋势类原始数据，解释动量分从哪来
    if (!isnan(q.ret60)) {
        snprintf(buf, sizeof(buf), "60日%+.0f%% 回撤%.0f%%", q.ret60, q.dd);
        textR(312, 216, buf, C_DIM, TFT_BLACK);
    }
    text(6, 216, "长按K2看K线", C_DIM, TFT_BLACK);
}

// ---------------------------------------------------------------- K 线页 ---

// 优先读当天缓存（K 线页是随手的，等不起网络）；没有才抓一次
static bool loadKlineData(int idx) {
    const char *sym = WATCH[idx];
    uint32_t key = 0;
    QfqSet fac = {};
    if (cacheReadKline(sym, kbars, key, &fac)) return true;

    // 直接抓到 kbars：失败时调用方会把 n 清 0 显示"数据不足"，
    // 不必再开一份 5.7KB 的中转缓冲
    if (fetchKline(http, sym, kbars, &fac)) {
        if (gDayKey) cacheWriteKline(sym, kbars, gDayKey, true);
        return true;
    }
    return false;
}

static void drawKlinePage() {
    if (detailIdx < 0) detailIdx = 0;
    if (detailIdx >= WATCH_N) detailIdx = WATCH_N - 1;

    int i = order[detailIdx];
    const Result &q = res[i];

    if (!loadKlineData(i)) kbars.n = 0;     // 拉不到就显示"数据不足"，别画上一只的

    KPal P = {C_BAR, C_DIM, C_UP, C_DOWN, C_FLAT, C_WARN};
    char nm[40];
    snprintf(nm, sizeof(nm), "%s",
             q.name[0] ? q.name : (WNAME[i][0] ? WNAME[i] : WATCH[i]));

    klineDraw(lcd, kbars, nm, WATCH[i] + 2,
              q.px, q.pct, q.ret60, q.dd, q.ytd,
              detailIdx, WATCH_N, klineRange, P);
}

// 从详情返回、或刷新后重绘排名表（不重新取数）
static void drawList() {
    clearBody();
    drawTitle();
    drawHeadRow();
    drawTable();
    drawFooter();
}

// K 线区间档位：按自然日。dir=+1 加一档（K1），dir=-1 减一档（K2）
static const int KLINE_RANGES[] = {30, 60, 120, 365};
#define KLINE_RANGE_N ((int)(sizeof(KLINE_RANGES) / sizeof(KLINE_RANGES[0])))

static void klineShiftRange(int dir) {
    int cur = KLINE_RANGE_N - 1;
    for (int i = 0; i < KLINE_RANGE_N; i++) {
        if (KLINE_RANGES[i] == klineRange) { cur = i; break; }
    }
    cur = (cur + dir + KLINE_RANGE_N) % KLINE_RANGE_N;   // 到头绕回，别夹死在两端
    klineRange = KLINE_RANGES[cur];
    drawKlinePage();                 // 只重画，K 线数据走当天缓存，不发请求
}

// ------------------------------------------------------------ 数据抓取 ---

// 快照：name / px / pct / pe / pb 一次拿全
//
// 分批 60 只：拼成一条 URL 的话，200 只就是 1800 字节，
// 有些网关/中间设备会直接掐掉超长 GET。60 只 ≈ 565 字节，稳妥。
static void fetchSnapshot(float *peArr, float *pbArr) {
    const int BATCH = 60;
    snapReqN = 0;
    for (int base = 0; base < WATCH_N; base += BATCH) {
        int end = base + BATCH;
        if (end > WATCH_N) end = WATCH_N;

        String url = "http://qt.gtimg.cn/q=";
        for (int i = base; i < end; i++) {
            if (i > base) url += ",";
            url += WATCH[i];
        }
        snapReqN++;
        HttpResp r = http.get(url, "https://gu.qq.com/", 15000);
        if (!r.ok()) continue;

        int pos = 0, guard = 0;
        while (guard++ < (end - base) * 2) {
            int v = r.body.indexOf("v_", pos);
            if (v < 0) break;
            int q1 = r.body.indexOf("=\"", v);
            if (q1 < 0) break;
            int q2 = r.body.indexOf('"', q1 + 2);
            if (q2 < 0) break;

            String sym = r.body.substring(v + 2, q1);
            int idx = findWatch(sym);
            if (idx >= 0 && (q2 - q1) > 100) {
                String c = r.body.substring(q1 + 2, q2);
                gbkToUtf8(nthField(c, 1), res[idx].name, sizeof(res[idx].name), 4);
                if (watchFixName(idx, res[idx].name)) gNameDirty = true;
                float px = nthField(c, 3).toFloat();
                if (px > 0) res[idx].px = px;
                res[idx].pct = nthField(c, 32).toFloat();
                float pe = nthField(c, 39).toFloat();
                float pb = nthField(c, 46).toFloat();
                peArr[idx] = (pe > 0) ? pe : NAN;
                pbArr[idx] = (pb > 0) ? pb : NAN;
            }
            pos = q2 + 1;
        }
    }
}

// ---- 取 K 线：当天缓存优先（交易时段内除外），网络失败退回旧缓存 ----
enum SrcKind { SRC_FAIL = 0, SRC_CACHE, SRC_NET, SRC_STALE };

static int getKline(const char *sym, KBars &b) {
    static KBars nb;                  // 1.6KB，别放栈上

    uint32_t key = 0;
    QfqSet fac = {};
    bool has = cacheReadKline(sym, b, key, &fac);
    bool fresh = has && gDayKey && key == gDayKey && !gSession;
    if (fresh && !gForce) return SRC_CACHE;

    if (fetchKline(http, sym, nb, &fac)) {
        b = nb;
        // 交易时段内当日那根还在变，必须覆盖
        if (gDayKey) cacheWriteKline(sym, b, gDayKey, true);
        return SRC_NET;
    }
    return has ? SRC_STALE : SRC_FAIL;
}

// ---- 取财务事实：当天缓存优先，只缓存三接口全成功的完整记录 ----
static int getFacts(const char *code, const char *market, FinFacts &out) {
    uint32_t key = 0;
    bool has = cacheReadFin(code, out, key);
    bool fresh = has && gDayKey && key == gDayKey;
    if (fresh && !gForce) return SRC_CACHE;

    fetchAllFin(http, String(code), market, tmpFacts);
    bool complete = tmpFacts.okFin && tmpFacts.okPred && tmpFacts.okVal;

    if (complete) {
        out = tmpFacts;
        if (gDayKey) cacheWriteFin(code, out, gDayKey);
        return SRC_NET;
    }

    // 不完整不落盘：可能是瞬时故障，下次刷新会重试。
    // 但本次能用的部分照用，别把整只股票打成 "--"。
    if (tmpFacts.okFin || tmpFacts.okPred || tmpFacts.okVal) {
        out = tmpFacts;
        return SRC_NET;
    }
    if (has) return SRC_STALE;

    out = FinFacts();     // 全失败：清空，避免沿用上一只的数据
    return SRC_FAIL;
}

static void sortByScore() {
    for (int i = 0; i < WATCH_N; i++) order[i] = i;
    std::sort(order, order + WATCH_N, [](int a, int b) {
        float sa = res[a].dim.total, sb = res[b].dim.total;
        bool na = isnan(sa), nb = isnan(sb);
        if (na && nb) return a < b;
        if (na) return false;
        if (nb) return true;
        return sa > sb;
    });
}

// --------------------------------------------------- 刷新账单（预算） ---
// 手动刷新的机器，按下去之后最想知道的就是"这一下到底要抓多少东西"。
// 屏幕和网页共用这一份现算结果：哪些数据一定会重抓、哪些命中缓存、
// 合计多少次请求、大概几秒。
//
// 命中与否只读缓存文件头（12 字节），不整份加载。

struct PlanCount {
    int klineNet = 0, klineCache = 0;
    int finNet = 0, finCache = 0;
    int facOk = 0, facOld = 0;      // 因子表有效 / 已超 30 天
};

// 各环节实测均值（ms）。快照一条 URL 覆盖 60 只（约 0.45s）；
// 日 K 一只一次（实测 0.26s）；财务一只三次（东财慢，单次约 0.55s）。
// 按这组数算：交易时段短刷 = 0.45 + 54×0.26 ≈ 15 秒，跟实测 14.9 秒对得上；
// 全量 = 0.45 + 0.26 + 54×0.26 + 162×0.55 ≈ 104 秒，跟"约 2 分钟"对得上。
// 界面写"约"，差一两秒无所谓，但别系统性偏低 —— 说 10 秒实际 15 秒会挨骂。
#define MS_SNAP   450
#define MS_KLINE  260
#define MS_FIN    550

static void planCount(PlanCount &o, uint32_t day, bool session) {
    o = PlanCount();
    for (int i = 0; i < WATCH_N; i++) {
        uint32_t kd = 0, fd = 0;
        bool hasK = cachePeekKline(WATCH[i], kd, fd);
        if (hasK && day && kd == day && !session) o.klineCache++;
        else o.klineNet++;
        if (fd > 0) { if (qfqStale(fd)) o.facOld++; else o.facOk++; }

        uint32_t dayF = 0;
        bool hasF = cachePeekFin(WATCH[i] + 2, dayF);
        if (hasF && day && dayF == day) o.finCache++;
        else o.finNet++;
    }
}

// 沪深300 基准跟日 K 走同一套缓存判据
static bool benchCached(uint32_t day, bool session) {
    uint32_t kd = 0, fd = 0;
    return cachePeekKline("sh000300", kd, fd) && day && kd == day && !session;
}

// ------------------------------------------------- 屏幕：本次刷新抓什么 ---
// 按 K0 之后先把账摊在屏幕上，再开始抓。抓取期间只有页脚的进度条在动，
// 这张账一直留着，抓完才换成排名表 —— 所以"这一下干了多少活"是看得见的，
// 不用等结束从总耗时去猜。
static void drawPlanScreen(uint32_t day, bool session) {
    lcd.fillRect(0, 0, 320, HEAD_Y, C_BAR);
    text(8, 7, "本次刷新", TFT_WHITE, C_BAR);
    drawClock(C_DIM, C_BAR);

    char buf[64];

    // 判据行：先说清楚这一刷为什么快 / 为什么慢
    const char *mode;
    uint16_t mcol = C_DIM;
    if (!day) {
        mode = "时间未同步，按全量跑";
        mcol = C_WARN;
    } else if (session) {
        mode = "交易时段，K线必重抓";
        mcol = C_WARN;
    } else {
        mode = "非交易时段，走当天缓存";
    }
    lcd.fillRect(0, 30, 320, 20, TFT_BLACK);
    text(6, 32, mode, mcol, TFT_BLACK);

    lcd.fillRect(0, 52, 320, 1, lcd.color565(38, 42, 50));

    PlanCount c;
    planCount(c, day, session);
    int snapReq = (WATCH_N + 59) / 60;
    bool bHit = benchCached(day, session);

    // 五行账：左边类别，右边这一刷的抓/缓
    // 16px 字体配 18px 行距：五行 + 合计 + 全量 + 上次实测 + 一行提示，
    // 从 y=56 排到 y=204，正好顶住页脚 FOOT_Y=220
    int y = 56;
    auto row = [&y, &buf](const char *label, const char *val, uint16_t col) {
        lcd.fillRect(0, y, 320, 18, TFT_BLACK);
        text(6, y + 1, label, C_DIM, TFT_BLACK);
        textR(314, y + 1, val, col, TFT_BLACK);
        y += 18;
    };

    snprintf(buf, sizeof(buf), "%d 次 永不缓存", snapReq);
    row("行情快照", buf, C_FLAT);

    snprintf(buf, sizeof(buf), "抓 %d 缓 %d", c.klineNet, c.klineCache);
    row("日K 320根", buf, c.klineNet > 0 ? TFT_WHITE : C_DIM);

    snprintf(buf, sizeof(buf), "抓 %d 缓 %d", c.finNet, c.finCache);
    row("财务三接口", buf, c.finNet > 0 ? TFT_WHITE : C_DIM);

    row("沪深300 基准", bHit ? "缓存命中" : "抓 1 次",
        bHit ? C_DIM : TFT_WHITE);

    if (c.facOld > 0) {
        snprintf(buf, sizeof(buf), "有效 %d 过期 %d", c.facOk, c.facOld);
        row("前复权因子", buf, C_WARN);
    } else {
        snprintf(buf, sizeof(buf), "有效 %d 只", c.facOk);
        row("前复权因子", buf, C_DIM);
    }

    lcd.fillRect(0, y + 1, 320, 1, lcd.color565(38, 42, 50));
    y += 5;

    // 合计：上面那五行加起来，就是这一刷的真实代价
    int  reqSoft = snapReq + (bHit ? 0 : 1) + c.klineNet + c.finNet * 3;
    long msSoft  = (long)snapReq * MS_SNAP + (long)c.klineNet * MS_KLINE
                 + (long)c.finNet * 3 * MS_FIN;
    snprintf(buf, sizeof(buf), "合计 %d 次，约 %ld 秒", reqSoft, (msSoft + 999) / 1000);
    text(6, y, buf, C_WARN, TFT_BLACK);
    y += 18;

    // 对照：按住 K0 会绕开全部缓存，这一档是上限
    int  reqHard = snapReq + 1 + WATCH_N + WATCH_N * 3;
    long msHard  = (long)snapReq * MS_SNAP + (long)WATCH_N * MS_KLINE
                 + (long)WATCH_N * 3 * MS_FIN;
    snprintf(buf, sizeof(buf), "全量 %d 次，约 %ld 秒（按住K0）",
             reqHard, (msHard + 999) / 1000);
    text(6, y, buf, C_DIM, TFT_BLACK);
    y += 18;

    // 上一次真抓了多少：预估可以糊弄，这一行不会。
    // costMs / 各计数器都是上一轮 refreshAll 留下的，此时还没被本次覆盖
    // （refreshAll 在调用本函数之后才清零），所以读到的正是"上次"。
    lcd.fillRect(0, y, 320, 16, TFT_BLACK);
    if (costMs == 0) {
        text(6, y, "上次：开机后还没刷过", C_DIM, TFT_BLACK);
    } else {
        int reqReal = snapReqN + netBenchN + netKlineN + netFinN * 3;
        snprintf(buf, sizeof(buf), "上次 %d 次 %.1f 秒",
                 reqReal, costMs / 1000.0f);
        text(6, y, buf, C_DIM, TFT_BLACK);
        if (staleN > 0) textR(314, y, "含过期", C_WARN, TFT_BLACK);
    }
    y += 17;

    // 最后一行顶到页脚为止：FOOT_Y=220，16px 字体正好 204..220
    text(6, y, "抓取中按键无效，抓完回排名表", C_DIM, TFT_BLACK);
}

static void refreshAll(bool force = false) {
    uint32_t t0 = millis();
    gForce = force;
    gDayKey = todayKey();
    gSession = inTradingSession();

    // 网页上把股票删光了也别崩：下面到处是 / WATCH_N
    if (WATCH_N <= 0) {
        cacheFinN = cacheKlineN = staleN = 0;
        netKlineN = netFinN = netBenchN = snapReqN = 0;
        clearBody();
        drawTitle();
        drawFooter();
        text(8, 100, "标的是空的", C_DIM, TFT_BLACK);
        text(8, 124, "在网页上添加股票", C_DIM, TFT_BLACK);
        return;
    }

    gBusy = true;

    // 池子刚变过，order[] 里还是上一轮的索引（可能指到已删掉的位置）。
    // 先恢复成恒等映射，网页在这期间翻看也不会读到越界项。
    for (int i = 0; i < WATCH_N; i++) order[i] = i;

    clearBody();
    // 先摊账再动手：这一刷抓什么、缓什么、大概几秒，屏幕上看完再等。
    // 注意顺序：这一行必须排在计数器清零之前 —— 账里那行"上次 N 次 X 秒"
    // 读的就是上一轮留下的计数器。
    drawPlanScreen(gDayKey, gSession);

    cacheFinN = cacheKlineN = staleN = 0;
    netKlineN = netFinN = netBenchN = snapReqN = 0;
    drawProgress(0, gDayKey ? "load" : "net");

    // ---- 基准指数 ----
    benchRet = NAN;
    {
        static KBars b;
        int src = getKline("sh000300", b);
        if (src == SRC_FAIL) {
            Serial.println("[bench] fail");
        } else {
            if (src == SRC_NET) netBenchN = 1;
            KStats st;
            computeStats(b, st);
            benchRet = st.ret60;
        }
    }

    // ---- 快照（全市场一次）+ PE/PB 分位 ----
    static float peArr[WATCH_MAX], pbArr[WATCH_MAX];
    static float pePct[WATCH_MAX], pbPct[WATCH_MAX];
    for (int i = 0; i < WATCH_N; i++) {
        peArr[i] = NAN;
        pbArr[i] = NAN;
    }
    fetchSnapshot(peArr, pbArr);

    // 分位只在个股之间算。标的池里已经不会出现指数了（watchLoad 会把
    // sh000xxx / sz399xxx 剔掉），所以这里不用再传排除表。
    // 背景：上证 16.7、深成指 34.1、创业板 43.5、科创50 102.3 混进来，
    // 会把个股位次整体推高 —— 航发动力因此从 79.6% 跳到 81.1%，
    // 正好跨过 80% 那条线，估值差了 6 分。
    pctileOf(peArr, WATCH_N, pePct, nullptr);
    pctileOf(pbArr, WATCH_N, pbPct, nullptr);

    // ---- 逐只：K线 + 财务 + 打分 ----
    okN = 0;
    for (int i = 0; i < WATCH_N; i++) {
        res[i].dim = DimScores();
        res[i].ok = false;
        // 快照没拿到名字时，先用池子里存的名字顶上（新加的股票、或断网时）
        if (!res[i].name[0] && WNAME[i][0]) {
            snprintf(res[i].name, sizeof(res[i].name), "%s", WNAME[i]);
        }

        static KBars b;
        int ksrc = getKline(WATCH[i], b);
        if (ksrc == SRC_CACHE) cacheKlineN++;
        if (ksrc == SRC_NET) netKlineN++;
        if (ksrc == SRC_STALE) staleN++;
        if (ksrc == SRC_FAIL) {
            drawProgress(i + 1, "kline");
            continue;
        }

        KStats st;
        computeStats(b, st);
        res[i].ret60 = st.ret60;
        res[i].ytd   = st.ytd;
        res[i].dd    = st.dd;
        if (isnan(res[i].px)) res[i].px = st.px;

        float rel = (!isnan(st.ret60) && !isnan(benchRet)) ? st.ret60 - benchRet : NAN;

        // 财务三接口（有缓存则 0 次请求）
        int fsrc = getFacts(WATCH[i] + 2, marketOf(WATCH[i]), sFin.f);
        if (fsrc == SRC_CACHE) cacheFinN++;
        if (fsrc == SRC_NET) netFinN++;
        if (fsrc == SRC_STALE) staleN++;

        factsToMetrics(sFin.f, peArr[i], pbArr[i], sFin.m);
        sFin.m.pePct = pePct[i];
        sFin.m.pbPct = pbPct[i];

        res[i].dim = scoreAll(sFin.m, st, rel, sFin.f.industry, sFin.f.concepts);

        // ST/*ST 风险警示股：综合分压到中性以下
        if (strstr(res[i].name, "ST") && res[i].dim.total > 54.0f) {
            res[i].dim.total = 54.0f;
        }

        res[i].ok = !isnan(res[i].dim.total);
        if (res[i].ok) okN++;

        drawProgress(i + 1, fsrc == SRC_CACHE ? "cache" : "score");

        // 200 只要跑几分钟，期间不能让网页完全失联。
        // 每 8 只放行一次请求 —— 这时候只是读，不会改池子（增删已被 gBusy 挡掉）。
        if ((i & 7) == 7) web.loop();
    }

    sortByScore();
    pageNum = (WATCH_N + ROWS - 1) / ROWS;
    if (pageNum < 1) pageNum = 1;
    if (pageIdx >= pageNum) pageIdx = 0;
    costMs = millis() - t0;

    // 新加的股票当时只存了代码，快照里学到真名后回写一次就够了
    if (gNameDirty) { watchSave(); gNameDirty = false; }

    gBusy = false;
    if (viewMode == 1) drawDetail();
    else drawList();

    Serial.printf("[refresh] %lums cache=%d kline=%d stale=%d ok=%d/%d\n",
                  (unsigned long)costMs, cacheFinN, cacheKlineN, staleN, okN, WATCH_N);
}

// -------------------------------------------------- 配网重置确认页 ---
// 以前 K0 按满 3 秒就直接 forget() 重启，屏幕上只有 0.7 秒闪一下。
// 可 K0 短按是刷新、按住 1 秒是强制重抓，想强刷时手一抖按过头就把 WiFi 弄丢了，
// 代价是重新配网。所以改成到点先弹确认页：
//   K1 确认 / K2 取消 / 15 秒不操作自动取消
static int      confirmMode = 0;          // 0=无 1=等待确认
static uint32_t confirmEndMs = 0;
static int      confirmSecShown = -1;

static void drawConfirmReset() {
    lcd.fillRect(0, 0, 320, 240, TFT_BLACK);
    lcd.fillRect(0, 0, 320, HEAD_Y, C_BAR);
    text(8, 7, "重置配网", TFT_WHITE, C_BAR);
    textR(312, 7, "需确认", C_WARN, C_BAR);

    text(8, 52, "将清除保存的 WiFi", TFT_WHITE, TFT_BLACK);
    text(8, 76, "重启后开热点重新配网", TFT_WHITE, TFT_BLACK);

    uint16_t box = lcd.color565(26, 26, 30);
    lcd.fillRect(0, 116, 320, 44, box);
    text(12, 128, "K1 确认", C_UP, box);
    text(140, 128, "K2 取消", C_FLAT, box);

    confirmSecShown = -1;                 // 让倒计时那一行下一轮重画
}

// 只剩几秒：每秒重画一次，让人知道它真会自己取消
static void drawConfirmLeft() {
    uint32_t now = millis();
    int left = (confirmEndMs > now) ? (int)((confirmEndMs - now + 999) / 1000) : 0;
    if (left == confirmSecShown) return;
    confirmSecShown = left;

    char buf[32];
    snprintf(buf, sizeof(buf), "%d 秒后自动取消", left);
    lcd.fillRect(0, 180, 320, 22, TFT_BLACK);
    text(8, 182, buf, left <= 3 ? C_WARN : C_DIM, TFT_BLACK);
}

// 取消 / 超时：回到进来时那一页（数据都在内存里，不重新取数）
static void confirmCancel() {
    confirmMode = 0;
    if (viewMode == 2)      drawKlinePage();
    else if (viewMode == 1) drawDetail();
    else                    drawList();
}

// ---------------------------------------------------------------- 按键 ---

static void handleKeys() {
    static bool p0 = false, p1 = false, p2 = false;
    static uint32_t d0 = 0, d1 = 0, d2 = 0;
    static bool longFired = false;
    static bool k1Fired = false;      // K1 长按已触发，松手时别再当短按
    static bool k2Fired = false;      // K2 长按已触发，松手时别再当短按

    // 长按触发时间：全部统一到 0.8 秒"到点即生效"（按住不放就进去，
    // 不必松手）。早先 K2 进 K 线要 2 秒，是担心翻页时误触，
    // 但实际用下来 2 秒太长，而且和 K1 的手感不一致。
    const uint32_t HOLD_NAV   = 800;
    const uint32_t HOLD_KLINE = 800;

    bool c0 = (digitalRead(0) == LOW);
    bool c1 = atk_io.key1Down();
    bool c2 = atk_io.key2Down();

    // ---- 确认页优先：只认 K1 确认 / K2 取消（K0 也当取消），其余全屏蔽 ----
    // 进来时手还按在 K0 上，所以这里只认"按下沿"，一直按着不算。
    if (confirmMode) {
        if (c1 && !p1) {
            lcd.fillRect(0, 180, 320, 22, TFT_BLACK);
            text(8, 182, "正在清除...", C_WARN, TFT_BLACK);
            portal.forget();
            delay(400);
            ESP.restart();
        } else if ((c2 && !p2) || (c0 && !p0)) {
            confirmCancel();
        } else if (millis() >= confirmEndMs) {
            confirmCancel();
        } else {
            drawConfirmLeft();
        }
        p0 = c0; p1 = c1; p2 = c2;
        return;
    }

    // ---- K0：列表页刷新 / 详情页与K线页返回；长按 3 秒弹重配网确认 ----
    if (c0 && !p0) { d0 = millis(); longFired = false; }
    if (c0 && !longFired && millis() - d0 > 3000) {
        longFired = true;
        confirmMode = 1;
        confirmEndMs = millis() + 15000;
        drawConfirmReset();
        p0 = c0; p1 = c1; p2 = c2;
        return;                 // 别让同一次 hold 再落进下面的短按逻辑
    }
    if (!c0 && p0 && !longFired && millis() - d0 > 40) {
        uint32_t held = millis() - d0;
        if (viewMode == 2) {
            // 回到来源页：从列表进的回列表（并翻到当前这只所在页），从详情进的回详情
            viewMode = klineFrom;
            if (viewMode == 1) {
                drawDetail();
            } else {
                pageIdx = detailIdx / ROWS;
                drawList();
            }
        } else if (viewMode == 1) {
            viewMode = 0;
            pageIdx = detailIdx / ROWS;
            drawList();
        } else {
            // 短按走增量（有缓存就秒出），按住 1 秒以上强制重抓
            refreshAll(held > 1000);
        }
    }

    // ---- K1：短按翻页/下一只；按住 0.8 秒到点即触发，不用等松手 ----
    //   列表 → 进详情（本页第一名）
    //   详情 → 回列表
    //   K线  → 区间加一档 30→60→120→365
    if (c1 && !p1) { d1 = millis(); k1Fired = false; }
    if (c1 && !k1Fired && millis() - d1 >= HOLD_NAV) {
        k1Fired = true;
        if (viewMode == 2) {
            klineShiftRange(+1);
        } else if (viewMode == 0) {
            detailIdx = pageIdx * ROWS;      // 列表没有光标，取本页排名最高的那只
            viewMode = 1;
            drawDetail();
        } else {
            viewMode = 0;
            pageIdx = detailIdx / ROWS;
            drawList();
        }
    }
    if (!c1 && p1 && !k1Fired) {
        if (viewMode == 2) {
            detailIdx = (detailIdx + 1) % WATCH_N;
            drawKlinePage();
        } else if (viewMode == 0) {
            if (pageNum > 0) {
                pageIdx = (pageIdx + 1) % pageNum;
                drawTitle();
                drawTable();
            }
        } else {
            detailIdx = (detailIdx + 1) % WATCH_N;
            drawDetail();
        }
    }

    // ---- K2：短按上页/上一只；长按 2 秒进日 K 线；K 线页内长按 0.8 秒区间减一档 ----
    if (c2 && !p2) { d2 = millis(); k2Fired = false; }
    if (c2 && !k2Fired && viewMode == 2 && millis() - d2 >= HOLD_NAV) {
        k2Fired = true;
        klineShiftRange(-1);                 // 和 K1 反向：365→120→60→30
    }
    if (c2 && !k2Fired && viewMode != 2 && millis() - d2 >= HOLD_KLINE) {
        k2Fired = true;
        if (viewMode == 0) {
            detailIdx = pageIdx * ROWS;      // 列表没有光标，取本页排名最高的那只
            klineFrom = 0;
        } else {
            klineFrom = 1;
        }
        viewMode = 2;
        drawKlinePage();
    }
    if (!c2 && p2) {
        if (!k2Fired) {
            if (viewMode == 0) {
                if (pageNum > 0) {
                    pageIdx = (pageIdx + pageNum - 1) % pageNum;
                    drawTitle();
                    drawTable();
                }
            } else if (viewMode == 2) {
                detailIdx = (detailIdx + WATCH_N - 1) % WATCH_N;
                drawKlinePage();
            } else {
                detailIdx = (detailIdx + WATCH_N - 1) % WATCH_N;
                drawDetail();
            }
        }
        k2Fired = false;
    }

    p0 = c0; p1 = c1; p2 = c2;
}

// ---------------------------------------------------------------- 网页 ---
// 网页只读取内存里的结果（order/res），不触发抓取，所以打不打开都不影响刷新

// 加股票时抓一次名字（GBK → UTF-8）。
// 抓不到也照加：名字留空，等下一次 refreshAll 的快照回填。
static bool fetchOneName(const char *sym, char *out, size_t outLen) {
    String url = "http://qt.gtimg.cn/q=";
    url += sym;
    HttpResp r = http.get(url, "https://gu.qq.com/", 8000);
    if (!r.ok()) return false;
    int q1 = r.body.indexOf("=\"");
    if (q1 < 0) return false;
    int q2 = r.body.indexOf('"', q1 + 2);
    if (q2 < 0 || q2 - q1 < 20) return false;
    String c = r.body.substring(q1 + 2, q2);
    String nm = nthField(c, 1);
    if (!nm.length()) return false;
    gbkToUtf8(nm, out, outLen, 8);
    return out[0] != 0;
}

static int webAddStock(const char *in, char *msg, int msgLen) {
    // 重算正在遍历 WATCH[]，这时候加/删会把下标搅乱
    if (gBusy) {
        snprintf(msg, msgLen, "正在重算，请稍候再试");
        return -1;
    }
    char sym[10];
    if (!watchNormalize(in, sym, sizeof(sym))) {
        snprintf(msg, msgLen, "代码格式不对，要 6 位数字");
        return WADD_BAD;
    }
    if (isIndexSym(sym)) {
        snprintf(msg, msgLen, "指数不参与打分");
        return WADD_BAD;
    }
    if (watchFind(sym) >= 0) {
        snprintf(msg, msgLen, "%s 已经在列表里", sym);
        return WADD_DUP;
    }
    if (WATCH_N >= WATCH_MAX) {
        snprintf(msg, msgLen, "最多 %d 只，先删掉几只", WATCH_MAX);
        return WADD_FULL;
    }

    char nm[36] = {0};
    fetchOneName(sym, nm, sizeof(nm));          // 失败就留空，刷新时补

    int rc = watchAdd(sym, nm[0] ? nm : nullptr);
    if (rc == WADD_OK) {
        snprintf(msg, msgLen, "已添加 %s %s", nm[0] ? nm : "新股", sym);
        gNeedRefresh = 1;
    } else if (rc == WADD_IO) {
        snprintf(msg, msgLen, "写闪存失败，请重试");
    } else {
        snprintf(msg, msgLen, "添加失败");
    }
    return rc;
}

static bool webDelStock(const char *sym) {
    if (gBusy) return false;
    int i = watchFind(sym);
    if (i < 0) return false;
    bool ok = watchDel(i);
    if (ok) {
        cacheDrop(sym + 2, sym);     // 顺手清掉它的 K 线和财务缓存
        gNeedRefresh = 1;
    }
    return ok;
}

static int webCount() { return WATCH_N; }

static void webRow(int i, WebRow &o) {
    if (i < 0 || i >= WATCH_N) return;
    int k = order[i];
    o.name  = res[k].name[0] ? res[k].name : (WNAME[k][0] ? WNAME[k] : WATCH[k]);
    o.code  = WATCH[k];
    o.total = res[k].dim.total;
    o.px    = res[k].px;
    o.pct   = res[k].pct;
    o.dim[0] = res[k].dim.growth;
    o.dim[1] = res[k].dim.profit;
    o.dim[2] = res[k].dim.quality;
    o.dim[3] = res[k].dim.valuation;
    o.dim[4] = res[k].dim.momentum;
    o.dim[5] = res[k].dim.theme;
}

// --------------------------------------------------- 网页：抓取计划 ---
// 手动刷新的机器，最需要说清的就是"这一刷到底会干多少活"：
// 哪些数据一定会重抓、哪些会命中缓存、预计多少次请求、大概几秒。
// 全部现算 —— 复用屏幕那份 planCount（同一套判据，屏幕和网页不会互相矛盾）。
//
// 追加进 out：一段 <div class='plan'> 的内部 HTML
//
// 每次打开网页都去翻 2×WATCH_N 个文件头太贵（200 只就是 400 次 open），
// 而影响结果的只有这几个量：日期、时段、池子内容、上次耗时、上次抓/缓计数。
// 把它们拼成一个 stamp，不变就直接复用上次生成的 HTML。
static String   gPlanHtml;
static uint32_t gPlanStamp = 0;
static bool     gPlanValid = false;

static uint32_t planStampOf(uint32_t day, bool session) {
    uint32_t h = 2166136261u;                       // FNV-1a，够散就行
    auto mix = [&h](uint32_t v) {
        h ^= v;
        h *= 16777619u;
    };
    mix(day);
    mix(session ? 1u : 0u);
    mix((uint32_t)WATCH_N);

    // 只混池子大小不够：删一只再加一只，大小没变但缓存命中情况全变了
    // （删掉的那只有缓存、新加的那只没有）。把代码串本身也混进去。
    for (int i = 0; i < WATCH_N; i++) {
        for (const char *p = WATCH[i]; *p; p++) mix((uint32_t)(uint8_t)*p);
        mix(0x2Cu);                       // 分隔符，避免 "ab"+"c" 和 "a"+"bc" 撞
    }

    mix((uint32_t)costMs);
    mix((uint32_t)netKlineN);
    mix((uint32_t)cacheKlineN);
    mix((uint32_t)netFinN);
    mix((uint32_t)cacheFinN);
    mix((uint32_t)netBenchN);
    mix((uint32_t)staleN);
    return h;
}

static void webPlan(String &out) {
    out += "<div class='ph'>本次刷新会抓什么</div>";

    if (WATCH_N <= 0) {
        out += "<div class='pn'>标的是空的，先在下面加一只。</div>";
        return;
    }

    // 正在刷新时不数文件：Flash 正被写入，再叠 108 次读会把这一刷拖更慢。
    // 直接报"进行中"，进度看屏幕上的进度条。
    if (gBusy) {
        static char b[220];
        snprintf(b, sizeof(b),
                 "<div class='pn'><span class='pv'>正在刷新中…</span> "
                 "共 %d 只，屏幕上有进度条。这一页只读内存，不会打断抓取。</div>",
                 WATCH_N);
        out += b;
        return;
    }

    // 这里必须现算，不能沿用 gDayKey/gSession：
    // 那两个是"上一次 refreshAll 开头"取的，机器放一夜不刷就会是昨天。
    // 页面要说的是"现在按 K0 会发生什么"，按 K0 时 refreshAll 也会重新取一次。
    // 两者用同一套判据（cache.h 的 todayKey / inTradingSession），所以对得上。
    uint32_t day = todayKey();
    bool session = inTradingSession();

    uint32_t stamp = planStampOf(day, session);
    if (gPlanValid && stamp == gPlanStamp) {
        out += gPlanHtml;            // 复用上次生成的那段
        return;
    }

    String &html = gPlanHtml;
    html = "";
    html.reserve(1600);

    PlanCount c;
    planCount(c, day, session);

    int snapReq = (WATCH_N + 59) / 60;
    long msEst = (long)snapReq * MS_SNAP + (long)c.klineNet * MS_KLINE
               + (long)c.finNet * 3 * MS_FIN;

    // ---- 环境一行：这天的判据 ----
    const char *mode;
    bool modeWarn = false;
    if (!day) {
        mode = "时间未同步 · 缓存全部失效，按全量跑";
        modeWarn = true;
    } else if (session) {
        mode = "交易时段 · K 线强制重抓（当日那根还在变）";
        modeWarn = true;
    } else {
        mode = "非交易时段 · 当天缓存全部可用";
    }
    html += modeWarn ? "<div class='pn'><span class='pw'>"
                     : "<div class='pn'><span>";
    html += mode;
    html += "</span></div>";

    // 512B 别放栈上：这段跑在 WebServer 回调里，和 loop 任务共用一个栈
    static char line[512];

    // ---- 逐类数据 ----
    html += "<table class='pt'>";

    // 快照
    snprintf(line, sizeof(line),
             "<tr><td>行情快照<br><span class='s'>涨跌 / 现价 / PE / PB</span></td>"
             "<td class='n'>重抓 %d 次</td><td class='s'>永不缓存</td></tr>", snapReq);
    html += line;

    // 日 K
    snprintf(line, sizeof(line),
             "<tr><td>日 K 线 320 根<br><span class='s'>新浪，不复权</span></td>"
             "<td class='n'>抓 %d · 缓存 %d</td><td class='s'>按天%s</td></tr>",
             c.klineNet, c.klineCache, session ? " · 时段内失效" : "");
    html += line;

    // 财务
    snprintf(line, sizeof(line),
             "<tr><td>财务三接口<br><span class='s'>F10 + 一致预期 + 估值</span></td>"
             "<td class='n'>抓 %d · 缓存 %d</td><td class='s'>按天</td></tr>",
             c.finNet, c.finCache);
    html += line;

    // 基准
    bool bHit = benchCached(day, session);
    snprintf(line, sizeof(line),
             "<tr><td>沪深300 基准<br><span class='s'>只取 ret60 算相对强弱</span></td>"
             "<td class='n'>%s</td><td class='s'>同上</td></tr>",
             bHit ? "缓存命中" : "抓 1 次");
    html += line;

    if (c.facOld > 0) {
        snprintf(line, sizeof(line),
                 "<tr><td>前复权因子<br><span class='s'>检出除权才补</span></td>"
                 "<td class='n'>有效 %d 只</td>"
                 "<td class='s'><span class='pw'>%d 只超 30 天</span></td></tr>",
                 c.facOk, c.facOld);
    } else {
        snprintf(line, sizeof(line),
                 "<tr><td>前复权因子<br><span class='s'>检出除权才补</span></td>"
                 "<td class='n'>有效 %d 只</td>"
                 "<td class='s'>30 天内</td></tr>", c.facOk);
    }
    html += line;

    html += "</table>";

    // ---- 合计 ----
    int  reqSoft = snapReq + (bHit ? 0 : 1) + c.klineNet + c.finNet * 3;
    int  reqHard = snapReq + 1 + WATCH_N + WATCH_N * 3;
    long msHard  = (long)snapReq * MS_SNAP + (long)WATCH_N * MS_KLINE
                 + (long)WATCH_N * 3 * MS_FIN;
    snprintf(line, sizeof(line),
             "<div class='pn'>K0 短按（走缓存）：<span class='pv'>%d 次 / 约 %ld 秒</span>"
             "　·　按住 1 秒（全量）：%d 次 / 约 %ld 秒%s</div>",
             reqSoft, (msEst + 999) / 1000,
             reqHard, (msHard + 999) / 1000,
             c.facOld > 0 ? "，另需补因子表" : "");
    html += line;

    // ---- 上一次实际 ----
    if (costMs == 0) {
        html += "<div class='pn'>上次刷新：开机后还没刷过</div>";
    } else {
        int reqReal = snapReqN + netBenchN + netKlineN + netFinN * 3;
        snprintf(line, sizeof(line),
                 "<div class='pn'>上次刷新：%d 次请求 / 耗时 %.1f 秒"
                 " · K 线抓 %d 缓 %d · 财务抓 %d 缓 %d%s</div>",
                 reqReal, costMs / 1000.0f,
                 netKlineN, cacheKlineN, netFinN, cacheFinN,
                 staleN > 0 ? " · 含过期" : "");
        html += line;
    }

    html += "<div class='pn' style='margin-top:5px'>刷新只有两个入口："
            "K0 短按（走缓存）/ 按住 1 秒（绕过缓存全量重抓）。"
            "没有定时器，放着不动数据不会变。</div>";

    gPlanStamp = stamp;
    gPlanValid = true;
    out += html;
}

static char gMeta[160];

static const char *webMeta() {
    float sum = 0;
    int n = 0;
    for (int i = 0; i < WATCH_N; i++) {
        float v = res[order[i]].dim.total;
        if (!isnan(v)) { sum += v; n++; }
    }
    char tm[12] = "--:--";
    time_t now = time(nullptr);
    if (now > 1700000000) {
        struct tm t;
        localtime_r(&now, &t);
        strftime(tm, sizeof(tm), "%m-%d %H:%M", &t);
    }
    snprintf(gMeta, sizeof(gMeta),
             "%d 只 · 均分 %.1f · 更新 %s · 缓存 %d/%d%s",
             n, n ? sum / (float)n : 0.0f, tm, cacheFinN, WATCH_N,
             staleN > 0 ? " · 含过期" : "");
    return gMeta;
}

// ---------------------------------------------------------------- 主流程 ---

void setup() {
    Serial.begin(115200);
    delay(200);
    pinMode(0, INPUT_PULLUP);

    Wire.begin(ATK_I2C_SDA, ATK_I2C_SCL);
    atk_io.begin();

    C_BAR  = lcd.color565(20, 38, 66);
    C_DIM  = lcd.color565(148, 150, 156);
    C_UP   = lcd.color565(232, 60, 60);    // 涨 = 红
    C_DOWN = lcd.color565(30, 165, 100);   // 跌 = 绿
    C_FLAT = lcd.color565(220, 220, 220);
    C_WARN = lcd.color565(230, 160, 40);

    lcd.init();
    lcd.setRotation(ATK_DEFAULT_ROTATION);
    lcd.fillScreen(TFT_BLACK);
    lcd.setFont(FONT);

    lcd.fillRect(0, 0, 320, HEAD_Y, C_BAR);
    text(8, 7, "股票前景", TFT_WHITE, C_BAR);

    char buf[64];
    snprintf(buf, sizeof(buf), "PSRAM %uK  HEAP %uK",
             (unsigned)(ESP.getPsramSize() / 1024),
             (unsigned)(ESP.getFreeHeap() / 1024));
    text(8, 44, buf, C_DIM, TFT_BLACK);

    String ssid, pass;
    bool connected = false;
    if (portal.load(ssid, pass)) {
        text(8, 68, "connecting...", C_DIM, TFT_BLACK);
        connected = portal.tryConnect(ssid, pass);
    }
    if (!connected) {
        text(8, 92, "AP: ATK-BOX-Stock", C_WARN, TFT_BLACK);
        text(8, 114, "连上后访问 192.168.4.1", C_DIM, TFT_BLACK);
        portal.startConfigPortal();
        ESP.restart();
    }
    text(8, 68, WiFi.localIP().toString().c_str(), C_DIM, TFT_BLACK);

    // 缓存要挂载，时间要同步：拿不到时间就不信任缓存，宁可慢
    bool fsOk = cacheBegin();
    bool tOk = syncClock();

    // 标的池要等 LittleFS 挂上才能读。挂不上也没关系：
    // watchLoad 会退回内置默认表，只是这次的增删存不下来。
    watchLoad();
    const char *msg;
    uint16_t mcol = C_DIM;
    if (!fsOk) {
        msg = "缓存不可用, 每次全量";
        mcol = C_WARN;
    } else if (!tOk) {
        msg = "时间未同步, 本次全量";
        mcol = C_WARN;
    } else {
        msg = "缓存就绪";
    }
    text(8, 92, msg, mcol, TFT_BLACK);

    // 板载网页：手机同一 WiFi 下打开 IP 就能看全表、下 CSV、加删股票
    web.begin(webCount, webRow, webMeta, webAddStock, webDelStock, webPlan);
    snprintf(buf, sizeof(buf), "网页 http://%s", WiFi.localIP().toString().c_str());
    text(8, 114, buf, C_DIM, TFT_BLACK);

    refreshAll(false);
}

void loop() {
    web.loop();          // 先伺候网页请求，按键轮询晚 5ms 无所谓

    // 网页上加了 / 删了股票：先空转 1.5 秒把浏览器那边的响应发完，
    // 再进 refreshAll（200 只可能阻塞几十秒）。在回调里直接调会把页面卡到超时。
    if (gNeedRefresh) {
        int mode = gNeedRefresh;
        gNeedRefresh = 0;
        uint32_t t = millis();
        while (millis() - t < 1500) {
            web.loop();
            delay(5);
        }
        refreshAll(mode == 2);
    }

    handleKeys();

    // 标题栏的钟：分钟一变就重画一次（整条重绘，只 30px 高，不闪）
    static int lastMin = -1;
    time_t now = time(nullptr);
    if (now > 1700000000) {
        struct tm tmv;
        localtime_r(&now, &tmv);
        int mm = tmv.tm_hour * 60 + tmv.tm_min;
        if (mm != lastMin) {
            lastMin = mm;
            if (viewMode == 0 && !confirmMode) drawTitle();
        }
    }
    delay(5);
}
