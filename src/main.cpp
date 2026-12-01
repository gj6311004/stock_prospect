// ============================================================
// ATK ESP32S3 BOX · 股票前景分析器
// ------------------------------------------------------------
// M1：日 K 线 + 趋势动量分 + 中文排名表
//   - 行情快照：腾讯 qt.gtimg.cn（明文 HTTP）
//   - 日 K 线  ：新浪 → 东财（明文 HTTP）
//   - 基准     ：沪深300 近 60 日涨幅，用于相对强弱修正
//   - 打分     ：均线结构 30% + 近60日 25% + 年初至今 25% + 回撤 20%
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
#include "gfont.h"
#include "kline.h"
#include "scoring.h"

LGFX lcd;
XL9555 atk_io;
WiFiPortal portal("ATK-BOX-Stock");
Http http;

// ---------------- 配色（涨红跌绿，A 股习惯） ----------------
static uint16_t C_BAR, C_DIM, C_UP, C_DOWN, C_FLAT, C_WARN;

#define ROWS      7           // 每页行数
#define ROW_H     24
#define TAB_Y     54

struct Result {
    char  name[24] = {0};
    float px = NAN, pct = NAN, score = NAN;
    float ret60 = NAN, ytd = NAN, dd = NAN;
    bool  ok = false;
};

static Result   res[WATCH_N];
static int      order[WATCH_N];
static int      pageIdx = 0;
static int      pageNum = 1;
static float    benchRet = NAN;
static uint32_t costMs = 0;
static int      okN = 0;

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

static void copyGBK(char *dst, const String &s, int cap) {
    int n = (int)s.length();
    if (n > cap - 1) {
        n = cap - 1;
        while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--;   // 不留半个汉字
    }
    memcpy(dst, s.c_str(), n);
    dst[n] = 0;
}

// ---------------------------------------------------------------- 绘制 ---

static void drawTitle() {
    lcd.fillRect(0, 0, 320, 28, C_BAR);
    drawCN(lcd, 8, 8, "股票前景", TFT_WHITE, C_BAR);
    lcd.setTextSize(1);
    lcd.setTextColor(C_DIM, C_BAR);
    lcd.setCursor(210, 10);
    if (okN > 0) lcd.printf("%d/%d ok", okN, WATCH_N);
}

static void drawStatus() {
    lcd.fillRect(0, 28, 320, 14, TFT_BLACK);
    lcd.setTextSize(1);
    lcd.setTextColor(C_DIM, TFT_BLACK);
    lcd.setCursor(6, 31);
    lcd.printf("%lus", (unsigned long)(costMs / 1000));
    lcd.setCursor(56, 31);
    lcd.print(http.forceHttps ? "HTTPS" : "HTTP");
    lcd.setCursor(104, 31);
    lcd.printf("heap %uK", (unsigned)(ESP.getFreeHeap() / 1024));
    lcd.setCursor(268, 31);
    lcd.printf("%d/%d", pageIdx + 1, pageNum);
}

static void drawHeadRow() {
    lcd.fillRect(0, 42, 320, 12, TFT_BLACK);
    drawCN(lcd, 18, 42, "名称", C_DIM, TFT_BLACK);
    drawCN(lcd, 88, 42, "评分", C_DIM, TFT_BLACK);
    drawCN(lcd, 148, 42, "涨跌", C_DIM, TFT_BLACK);
    drawCN(lcd, 228, 42, "代码", C_DIM, TFT_BLACK);
}

static void drawRow(int r, int rank, int i) {
    int y = TAB_Y + r * ROW_H;
    lcd.fillRect(0, y, 320, ROW_H, TFT_BLACK);

    const Result &q = res[i];

    lcd.setTextSize(1);
    lcd.setTextColor(C_DIM, TFT_BLACK);
    lcd.setCursor(4, y + 8);
    lcd.printf("%2d", rank);

    if (q.name[0]) drawCNn(lcd, 18, y + 6, q.name, 5, TFT_WHITE, TFT_BLACK);

    if (isnan(q.score)) {
        lcd.setTextColor(C_DIM, TFT_BLACK);
        lcd.setTextSize(2);
        lcd.setCursor(88, y + 4);
        lcd.print(" --");
    } else {
        uint16_t col = (q.score >= 70) ? C_UP : (q.score >= 60 ? C_WARN : C_FLAT);
        lcd.setTextColor(col, TFT_BLACK);
        lcd.setTextSize(2);
        lcd.setCursor(88, y + 4);
        lcd.printf("%5.1f", q.score);
    }

    if (isnan(q.pct)) {
        lcd.setTextColor(C_DIM, TFT_BLACK);
        lcd.setTextSize(2);
        lcd.setCursor(154, y + 4);
        lcd.print("  --");
    } else {
        uint16_t col = (q.pct > 0.0005f) ? C_UP : (q.pct < -0.0005f ? C_DOWN : C_FLAT);
        lcd.setTextColor(col, TFT_BLACK);
        lcd.setTextSize(2);
        lcd.setCursor(154, y + 4);
        lcd.printf("%+5.1f%%", q.pct);
    }

    lcd.setTextSize(1);
    lcd.setTextColor(C_DIM, TFT_BLACK);
    lcd.setCursor(230, y + 8);
    lcd.print(WATCH[i]);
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

static void drawFooter() {
    lcd.fillRect(0, 224, 320, 16, TFT_BLACK);
    drawCN(lcd, 6, 226, "K0刷新 K1下页 K2上页", C_DIM, TFT_BLACK);
}

static void drawProgress(int done, const char *label) {
    lcd.fillRect(0, 224, 320, 16, TFT_BLACK);
    lcd.setTextSize(1);
    lcd.setTextColor(C_DIM, TFT_BLACK);
    lcd.setCursor(6, 227);
    lcd.printf("%s %d/%d", label, done, WATCH_N);
    lcd.fillRect(84, 230, 230, 4, lcd.color565(40, 40, 44));
    int w = 230 * done / WATCH_N;
    if (w > 0) lcd.fillRect(84, 230, w, 4, C_BAR);
}

// ------------------------------------------------------------ 数据抓取 ---

static void fetchSnapshot() {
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
            copyGBK(res[idx].name, nthField(c, 1), sizeof(res[idx].name));
            float px = nthField(c, 3).toFloat();
            if (px > 0) res[idx].px = px;
            res[idx].pct = nthField(c, 32).toFloat();
        }
        pos = q2 + 1;
    }
}

static void sortByScore() {
    for (int i = 0; i < WATCH_N; i++) order[i] = i;
    std::sort(order, order + WATCH_N, [](int a, int b) {
        float sa = res[a].score, sb = res[b].score;
        bool na = isnan(sa), nb = isnan(sb);
        if (na && nb) return a < b;
        if (na) return false;
        if (nb) return true;
        return sa > sb;
    });
}

static void refreshAll() {
    uint32_t t0 = millis();
    drawProgress(0, "refresh");

    benchRet = NAN;
    {
        KBars b;
        if (fetchKline(http, "sh000300", b)) {
            KStats st;
            computeStats(b, st);
            benchRet = st.ret60;
        }
    }

    fetchSnapshot();

    okN = 0;
    for (int i = 0; i < WATCH_N; i++) {
        res[i].score = NAN;
        res[i].ok = false;

        KBars b;
        if (fetchKline(http, WATCH[i], b)) {
            KStats st;
            computeStats(b, st);
            res[i].ret60 = st.ret60;
            res[i].ytd   = st.ytd;
            res[i].dd    = st.dd;
            if (isnan(res[i].px)) res[i].px = st.px;

            float rel = (!isnan(st.ret60) && !isnan(benchRet))
                            ? st.ret60 - benchRet : NAN;
            res[i].score = scoreMomentum(st, rel);
            res[i].ok = !isnan(res[i].score);
            if (res[i].ok) okN++;
        }
        drawProgress(i + 1, "kline");
        delay(25);
    }

    sortByScore();
    pageNum = (WATCH_N + ROWS - 1) / ROWS;
    if (pageIdx >= pageNum) pageIdx = 0;
    costMs = millis() - t0;

    drawTitle();
    drawStatus();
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
        drawCN(lcd, 40, 110, "重置配网", TFT_WHITE, TFT_BLACK);
        delay(700);
        portal.forget();
        ESP.restart();
    }
    if (!c0 && p0 && !longFired && millis() - downAt > 40) {
        refreshAll();
    }

    if (!c1 && p1 && pageNum > 0) {
        pageIdx = (pageIdx + 1) % pageNum;
        drawStatus();
        drawTable();
    }
    if (!c2 && p2 && pageNum > 0) {
        pageIdx = (pageIdx + pageNum - 1) % pageNum;
        drawStatus();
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

    lcd.fillRect(0, 0, 320, 28, C_BAR);
    drawCN(lcd, 8, 8, "股票前景", TFT_WHITE, C_BAR);

    lcd.setTextSize(1);
    lcd.setTextColor(C_DIM, TFT_BLACK);
    lcd.setCursor(8, 60);
    lcd.printf("PSRAM %uK  HEAP %uK",
               (unsigned)(ESP.getPsramSize() / 1024),
               (unsigned)(ESP.getFreeHeap() / 1024));

    String ssid, pass;
    bool connected = false;
    if (portal.load(ssid, pass)) {
        lcd.setCursor(8, 78);
        lcd.print("connecting...");
        connected = portal.tryConnect(ssid, pass);
    }
    if (!connected) {
        lcd.setCursor(8, 96);
        lcd.print("AP: ATK-BOX-Stock -> 192.168.4.1");
        portal.startConfigPortal();
        ESP.restart();
    }
    lcd.setCursor(8, 78);
    lcd.print(WiFi.localIP().toString().c_str());

    drawStatus();
    drawHeadRow();
    refreshAll();
}

void loop() {
    handleKeys();
    delay(20);
}
