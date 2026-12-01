// ============================================================
// ATK ESP32S3 BOX · 股票前景分析器
// ------------------------------------------------------------
// M2：完整六维打分
//   成长性 0.22 / 趋势动量 0.20 / 盈利能力 0.15
//   估值   0.15 / 赛道景气 0.15 / 财务质量 0.13
//
// 数据链路（全部明文 HTTP）
//   行情快照  腾讯 qt.gtimg.cn              1 次 / 全市场
//   日 K 线   新浪 -> 东财                  1 次 / 只
//   财务指标  东财 F10（只取 13 字段）      1 次 / 只
//   一致预期  东财 RESPREDICT（行业/概念）  1 次 / 只
//   估值快照  东财 VALUEANALYSIS（PEG）     1 次 / 只
//
// 中文：接口给 GBK，入口转 UTF-8，屏幕走 LovyanGFX 内置 efontCN_16
//
// 按键：K0 短按刷新 / K0 长按3秒重配网 / K1 下页 / K2 上页
// ============================================================
#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <algorithm>

#include "lgfx.h"
#include "atk_hardware.h"
#include "wifi_portal.h"
#include "net_http.h"
#include "watchlist.h"
#include "gbk_text.h"
#include "kline.h"
#include "scoring.h"
#include "score6.h"
#include "em_fin.h"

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

static Result   res[WATCH_N];
static int      order[WATCH_N];
static int      pageIdx = 0;
static int      pageNum = 1;
static float    benchRet = NAN;
static uint32_t costMs = 0;
static int      okN = 0;

static StockFin sFin;                 // 复用，避免每只都在栈上开 900 字节

// ------------------------------------------------------------ 小工具 ---

static int findWatch(const String &sym) {
    for (int i = 0; i < WATCH_N; i++) {
        if (sym == WATCH[i]) return i;
    }
    return -1;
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

static void drawTitle() {
    lcd.fillRect(0, 0, 320, HEAD_Y, C_BAR);
    text(8, 7, "股票前景", TFT_WHITE, C_BAR);

    char buf[48];
    snprintf(buf, sizeof(buf), "%lus %s %d/%d", (unsigned long)(costMs / 1000),
             http.forceHttps ? "HTTPS" : "HTTP", pageIdx + 1, pageNum);
    textR(312, 7, buf, C_DIM, C_BAR);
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
    text(6, FOOT_Y + 2, "K0刷新 K1下页 K2上页", C_DIM, TFT_BLACK);
    char buf[16];
    snprintf(buf, sizeof(buf), "%d/%d", okN, WATCH_N);
    textR(312, FOOT_Y + 2, buf, C_DIM, TFT_BLACK);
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

// ------------------------------------------------------------ 数据抓取 ---

// 快照：name / px / pct / pe / pb 一次拿全
static void fetchSnapshot(float *peArr, float *pbArr) {
    String url = "http://qt.gtimg.cn/q=";
    for (int i = 0; i < WATCH_N; i++) {
        if (i) url += ",";
        url += WATCH[i];
    }
    HttpResp r = http.get(url, "https://gu.qq.com/", 15000);
    if (!r.ok()) return;

    int pos = 0, guard = 0;
    while (guard++ < WATCH_N * 2) {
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

static void refreshAll() {
    uint32_t t0 = millis();
    clearBody();
    drawProgress(0, "bench");

    // ---- 基准指数 ----
    benchRet = NAN;
    {
        KBars b;
        if (fetchKline(http, "sh000300", b)) {
            KStats st;
            computeStats(b, st);
            benchRet = st.ret60;
        }
    }

    // ---- 快照（全市场一次）+ PE/PB 分位 ----
    static float peArr[WATCH_N], pbArr[WATCH_N];
    static float pePct[WATCH_N], pbPct[WATCH_N];
    for (int i = 0; i < WATCH_N; i++) {
        peArr[i] = NAN;
        pbArr[i] = NAN;
    }
    fetchSnapshot(peArr, pbArr);

    // 分位在本组 58 只内计算，与 PC 版 peer_ctx 的口径一致
    pctileOf(peArr, WATCH_N, pePct);
    pctileOf(pbArr, WATCH_N, pbPct);

    // ---- 逐只：K线 + 财务 + 打分 ----
    okN = 0;
    for (int i = 0; i < WATCH_N; i++) {
        res[i].dim = DimScores();
        res[i].ok = false;

        KBars b;
        if (!fetchKline(http, WATCH[i], b)) {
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

        // 财务三接口（失败不影响动量维度，其余维度自然降权）
        fetchAllFin(http, String(WATCH[i] + 2), marketOf(WATCH[i]),
                    peArr[i], pbArr[i], sFin);
        sFin.m.pePct = pePct[i];
        sFin.m.pbPct = pbPct[i];

        res[i].dim = scoreAll(sFin.m, st, rel, sFin.industry, sFin.concepts);

        // ST/*ST 风险警示股：综合分压到中性以下
        if (strstr(res[i].name, "ST") && res[i].dim.total > 54.0f) {
            res[i].dim.total = 54.0f;
        }

        res[i].ok = !isnan(res[i].dim.total);
        if (res[i].ok) okN++;

        drawProgress(i + 1, "score");
        delay(20);
    }

    sortByScore();
    pageNum = (WATCH_N + ROWS - 1) / ROWS;
    if (pageIdx >= pageNum) pageIdx = 0;
    costMs = millis() - t0;

    clearBody();
    drawTitle();
    drawHeadRow();
    drawTable();
    drawFooter();
}

// ---------------------------------------------------------------- 按键 ---

static void handleKeys() {
    static bool p0 = false, p1 = false, p2 = false;
    static uint32_t downAt = 0;
    static bool longFired = false;

    bool c0 = (digitalRead(0) == LOW);
    bool c1 = atk_io.key1Down();
    bool c2 = atk_io.key2Down();

    if (c0 && !p0) { downAt = millis(); longFired = false; }
    if (c0 && !longFired && millis() - downAt > 3000) {
        longFired = true;
        lcd.fillScreen(TFT_BLACK);
        text(110, 110, "重置配网", TFT_WHITE, TFT_BLACK);
        delay(700);
        portal.forget();
        ESP.restart();
    }
    if (!c0 && p0 && !longFired && millis() - downAt > 40) {
        refreshAll();
    }

    if (!c1 && p1 && pageNum > 0) {
        pageIdx = (pageIdx + 1) % pageNum;
        drawTitle();
        drawTable();
    }
    if (!c2 && p2 && pageNum > 0) {
        pageIdx = (pageIdx + pageNum - 1) % pageNum;
        drawTitle();
        drawTable();
    }

    p0 = c0; p1 = c1; p2 = c2;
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

    refreshAll();
}

void loop() {
    handleKeys();
    delay(20);
}
