// ============================================================
// ATK ESP32S3 BOX · 股票前景分析器
// ------------------------------------------------------------
// M0 里程碑：验证整条链路
//   点屏 + XL9555 背光 + WiFi 配网 + 明文 HTTP 抓腾讯行情
//   后续 M1 起逐步接入 K 线 / 财务 / 六维打分 / 中文字库
//
// 编译：GitHub Actions（本机不装工具链）
// 按键：K0(BOOT) 短按刷新，长按 3 秒重新配网
// ============================================================
#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>

#include "lgfx.h"
#include "atk_hardware.h"
#include "wifi_portal.h"
#include "net_http.h"

LGFX lcd;
XL9555 atk_io;
WiFiPortal portal("ATK-BOX-Stock");
Http http;

// ---------------- 标的池（M0 先用 7 只，后续读数组/网页配置） ----------------
#define WATCH_N 7
static const char *WATCH[WATCH_N] = {
    "sh603019",   // 中科曙光
    "sz002230",   // 科大讯飞
    "sh688256",   // 寒武纪
    "sz002594",   // 比亚迪
    "sh601127",   // 赛力斯
    "sz300750",   // 宁德时代
    "sh601138",   // 工业富联
};

// ---------------- 配色（涨红跌绿，A 股习惯） ----------------
static uint16_t C_BAR, C_DIM, C_UP, C_DOWN, C_FLAT;

struct Quote {
    const char *sym = "";
    float price = 0, prev = 0, pct = 0;
    bool ok = false;
};

static Quote quotes[WATCH_N];

static uint32_t lastRefresh = 0;
static bool     refreshing = false;
static uint32_t okCount = 0, failCount = 0;

// ------------------------------------------------------------ 文本工具 ---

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

static float fnum(const String &s) {
    if (!s.length()) return 0;
    return s.toFloat();
}

// ------------------------------------------------------------ 行情抓取 ---

static bool parseTencent(const String &body) {
    int pos = 0, got = 0;
    for (int i = 0; i < WATCH_N; i++) {
        quotes[i] = Quote();
        quotes[i].sym = WATCH[i];
    }

    while (got < WATCH_N) {
        int v = body.indexOf("v_", pos);
        if (v < 0) break;
        int q1 = body.indexOf("=\"", v);
        if (q1 < 0) break;
        int q2 = body.indexOf('"', q1 + 2);
        if (q2 < 0) break;

        String sym = body.substring(v + 2, q1);
        String c   = body.substring(q1 + 2, q2);
        pos = q2 + 1;
        if (c.length() < 100) continue;            // 停牌/无数据

        for (int i = 0; i < WATCH_N; i++) {
            if (sym != WATCH[i]) continue;
            float px   = fnum(nthField(c, 3));
            float prev = fnum(nthField(c, 4));
            float pct  = fnum(nthField(c, 32));
            if (px <= 0) break;
            quotes[i].sym   = WATCH[i];
            quotes[i].price = px;
            quotes[i].prev  = prev;
            quotes[i].pct   = pct;
            quotes[i].ok    = true;
            got++;
            break;
        }
    }
    return got > 0;
}

static bool fetchQuotes() {
    String url = "http://qt.gtimg.cn/q=";
    for (int i = 0; i < WATCH_N; i++) {
        if (i) url += ",";
        url += WATCH[i];
    }

    HttpResp r = http.get(url, "https://gu.qq.com/", 8000);
    if (r.ok() && parseTencent(r.body)) return true;

    // 失败多半是被劫持，升级 HTTPS 再试一次
    http.forceHttps = true;
    String httpsUrl = "https://qt.gtimg.cn/q=";
    for (int i = 0; i < WATCH_N; i++) {
        if (i) httpsUrl += ",";
        httpsUrl += WATCH[i];
    }
    r = http.get(httpsUrl, "https://gu.qq.com/", 12000);
    return r.ok() && parseTencent(r.body);
}

// ---------------------------------------------------------------- 绘制 ---

static void drawStatus() {
    lcd.fillRect(0, 32, 320, 16, TFT_BLACK);
    lcd.setTextSize(1);
    lcd.setTextColor(C_DIM, TFT_BLACK);
    lcd.setCursor(6, 36);
    lcd.printf("IP %s  PSRAM %uK  HEAP %uK  %s",
               WiFi.localIP().toString().c_str(),
               (unsigned)(ESP.getPsramSize() / 1024),
               (unsigned)(ESP.getFreeHeap() / 1024),
               http.forceHttps ? "HTTPS" : "HTTP");
}

static void drawHeaderRow() {
    lcd.fillRect(0, 50, 320, 14, TFT_BLACK);
    lcd.setTextSize(1);
    lcd.setTextColor(C_DIM, TFT_BLACK);
    lcd.setCursor(10, 53);
    lcd.print("CODE");
    lcd.setCursor(146, 53);
    lcd.print("PRICE");
    lcd.setCursor(248, 53);
    lcd.print("CHG%");
}

static void drawRow(int i) {
    int y = 66 + i * 23;
    lcd.fillRect(0, y, 320, 23, TFT_BLACK);
    lcd.setTextSize(2);

    const Quote &q = quotes[i];
    uint16_t col = C_FLAT;
    if (q.ok) col = (q.pct > 0.0005f) ? C_UP : (q.pct < -0.0005f ? C_DOWN : C_FLAT);

    lcd.setTextColor(TFT_WHITE, TFT_BLACK);
    lcd.setCursor(10, y + 3);
    lcd.print(q.sym);

    if (!q.ok) {
        lcd.setTextColor(C_DIM, TFT_BLACK);
        lcd.setCursor(150, y + 3);
        lcd.print("--");
        lcd.setCursor(252, y + 3);
        lcd.print("--");
        return;
    }

    lcd.setTextColor(TFT_WHITE, TFT_BLACK);
    lcd.setCursor(146, y + 3);
    lcd.printf("%7.2f", q.price);

    lcd.setTextColor(col, TFT_BLACK);
    lcd.setCursor(248, y + 3);
    lcd.printf("%+5.1f%%", q.pct);
}

static void drawAll() {
    for (int i = 0; i < WATCH_N; i++) drawRow(i);
}

static void drawBootLine(int row, const char *label, bool ok, const char *extra = nullptr) {
    lcd.setTextSize(1);
    lcd.setTextColor(TFT_WHITE, TFT_BLACK);
    lcd.setCursor(14, 96 + row * 18);
    lcd.print(label);
    lcd.setTextColor(ok ? C_UP : C_DOWN, TFT_BLACK);
    lcd.setCursor(150, 96 + row * 18);
    lcd.print(ok ? "OK" : "FAIL");
    if (extra) {
        lcd.setTextColor(C_DIM, TFT_BLACK);
        lcd.setCursor(200, 96 + row * 18);
        lcd.print(extra);
    }
}

static void refresh() {
    if (refreshing) return;
    refreshing = true;
    lcd.fillRect(0, 220, 320, 20, TFT_BLACK);
    lcd.setTextSize(1);
    lcd.setTextColor(C_DIM, TFT_BLACK);
    lcd.setCursor(10, 224);
    lcd.print("updating...");

    uint32_t t0 = millis();
    bool ok = fetchQuotes();
    if (ok) okCount++; else failCount++;
    lastRefresh = millis();

    drawAll();
    drawStatus();

    lcd.fillRect(0, 220, 320, 20, TFT_BLACK);
    lcd.setTextSize(1);
    lcd.setTextColor(C_DIM, TFT_BLACK);
    lcd.setCursor(10, 224);
    lcd.printf("%s  %lums  ok:%lu fail:%lu", ok ? "OK" : "FAILED",
               (unsigned long)(millis() - t0),
               (unsigned long)okCount, (unsigned long)failCount);
    refreshing = false;
}

// ---------------------------------------------------------------- 按键 ---

static bool key0Down() { return digitalRead(0) == LOW; }

static void handleKeys() {
    static uint32_t downAt = 0;
    static bool wasDown = false;
    static bool longFired = false;

    bool now = key0Down();
    if (now && !wasDown) { downAt = millis(); longFired = false; }
    if (now && !longFired && millis() - downAt > 3000) {
        longFired = true;
        lcd.fillScreen(TFT_BLACK);
        lcd.setTextSize(2);
        lcd.setTextColor(TFT_WHITE, TFT_BLACK);
        lcd.setCursor(30, 110);
        lcd.print("reset wifi...");
        delay(800);
        portal.forget();
        ESP.restart();
    }
    if (!now && wasDown && !longFired && millis() - downAt > 40) {
        refresh();
    }
    wasDown = now;
}

// ---------------------------------------------------------------- 主流程 ---

void setup() {
    Serial.begin(115200);
    delay(200);
    pinMode(0, INPUT_PULLUP);            // K0 / BOOT

    Wire.begin(ATK_I2C_SDA, ATK_I2C_SCL);
    atk_io.begin();                       // 点亮背光

    C_BAR  = lcd.color565(20, 38, 66);
    C_DIM  = lcd.color565(150, 152, 158);
    C_UP   = lcd.color565(232, 60, 60);   // 涨 = 红
    C_DOWN = lcd.color565(30, 165, 100);  // 跌 = 绿
    C_FLAT = lcd.color565(220, 220, 220);

    lcd.init();
    lcd.setRotation(ATK_DEFAULT_ROTATION);
    lcd.fillScreen(TFT_BLACK);

    lcd.fillRect(0, 0, 320, 32, C_BAR);
    lcd.setTextSize(2);
    lcd.setTextColor(TFT_WHITE);
    lcd.setCursor(10, 8);
    lcd.print("STOCK ANALYZER");
    lcd.setTextSize(1);
    lcd.setCursor(284, 12);
    lcd.print("M0");

    // ---- 硬件自检 ----
    bool psram = ESP.getPsramSize() > 0;
    drawBootLine(0, "PSRAM", psram,
                 psram ? (String(ESP.getPsramSize() / 1024) + "K").c_str() : nullptr);
    Wire.beginTransmission(ATK_XL9555_ADDR);
    bool i2cOk = (Wire.endTransmission() == 0);
    drawBootLine(1, "I2C XL9555", i2cOk, nullptr);

    // ---- WiFi ----
    String ssid, pass;
    bool connected = false;
    if (portal.load(ssid, pass)) {
        lcd.setTextSize(1);
        lcd.setTextColor(C_DIM, TFT_BLACK);
        lcd.setCursor(14, 136);
        lcd.printf("connecting %s ...", ssid.c_str());
        connected = portal.tryConnect(ssid, pass);
    }
    drawBootLine(2, "WiFi", connected);

    if (!connected) {
        lcd.setTextSize(1);
        lcd.setTextColor(C_DIM, TFT_BLACK);
        lcd.setCursor(14, 160);
        lcd.print("AP: ATK-BOX-Stock  ->  192.168.4.1");
        portal.startConfigPortal();
        ESP.restart();
    }

    lcd.setTextSize(1);
    lcd.setTextColor(C_DIM, TFT_BLACK);
    lcd.setCursor(14, 160);
    lcd.print(WiFi.localIP().toString().c_str());

    delay(400);

    // ---- 首屏 ----
    lcd.fillScreen(TFT_BLACK);
    lcd.fillRect(0, 0, 320, 32, C_BAR);
    lcd.setTextSize(2);
    lcd.setTextColor(TFT_WHITE);
    lcd.setCursor(10, 8);
    lcd.print("STOCK ANALYZER");
    drawHeaderRow();
    drawStatus();
    refresh();
}

void loop() {
    handleKeys();
    if (!refreshing && millis() - lastRefresh > 60000UL) {
        refresh();
    }
    delay(20);
}
