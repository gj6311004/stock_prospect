#pragma once
// ============================================================
// 轻量 HTTP 客户端（HTTP 优先，HTTPS 兜底）
//
// 为什么不默认 HTTPS:
//   ESP32-S3 上每次 TLS 握手要 1~2 秒 + 约 40KB 堆, 而本工程一次刷新
//   要发 200+ 请求。三条数据源都支持明文 HTTP, 所以走 HTTP 主通道,
//   只有被劫持/失败时才升级到 HTTPS。
//
// 同时处理:
//   - Connection: close 的读到断开
//   - Content-Length 与 Transfer-Encoding: chunked 两种报文
//   - 强制 Accept-Encoding: identity, 避免收到 gzip 解不开
// ============================================================
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

struct HttpResp {
    int      status = -1;
    String   body;
    uint32_t ms = 0;
    bool ok() const { return status == 200 && body.length() > 0; }
};

class Http {
public:
    // 被运营商劫持过就置 true，之后一律走 HTTPS
    bool forceHttps = false;

    void setUserAgent(const char *ua) { _ua = ua; }

    HttpResp get(const String &url, const char *referer = nullptr,
                 uint32_t timeoutMs = 9000) {
        HttpResp r;
        bool https = url.startsWith("https://") || forceHttps;
        String host, path;
        uint16_t port = 0;
        if (!splitUrl(url, host, port, path, https)) return r;

        if (https) return doGet(host, port, path, referer, timeoutMs, true);
        r = doGet(host, port, path, referer, timeoutMs, false);
        // 只有"看起来被劫持"才升级 HTTPS 重试一次。
        // 以前是任何失败都升级：对方限流回个空包（东财偶尔这样）就会把
        // forceHttps 永久置 true，之后 200 多个请求全走 TLS，每次多 1~2 秒。
        // 连不上/超时/空报文只是限流，换源比换协议划算。
        if (!r.ok() && looksHijacked(r)) {
            forceHttps = true;
            HttpResp r2 = doGet(host, 443, path, referer, timeoutMs, true);
            if (r2.ok()) return r2;
        }
        return r;
    }

    // 让文本请求可复用同一连接（K 线批量抓取时省掉重复 TCP 握手）
    void setKeepAlive(bool v) { _keepAlive = v; }

private:
    // 判据：3xx 跳转，或者返回了一坨 HTML（运营商插页广告那种）
    static bool looksHijacked(const HttpResp &r) {
        if (r.status >= 300 && r.status < 400) return true;
        String b = r.body.substring(0, 256);
        b.toLowerCase();
        return b.indexOf("<html") >= 0 || b.indexOf("<!doctype") >= 0;
    }
    const char *_ua =
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
        "(KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36";
    bool _keepAlive = false;

    static bool splitUrl(const String &url, String &host, uint16_t &port,
                         String &path, bool &https) {
        https = url.startsWith("https://");
        int start = https ? 8 : 7;
        if (url.length() <= (unsigned)start) return false;
        int slash = url.indexOf('/', start);
        String hp = (slash < 0) ? url.substring(start) : url.substring(start, slash);
        path = (slash < 0) ? String("/") : url.substring(slash);
        int colon = hp.indexOf(':');
        if (colon > 0) {
            host = hp.substring(0, colon);
            port = (uint16_t)hp.substring(colon + 1).toInt();
        } else {
            host = hp;
            port = https ? 443 : 80;
        }
        return host.length() > 0;
    }

    HttpResp doGet(const String &host, uint16_t port, const String &path,
                   const char *referer, uint32_t timeoutMs, bool tls) {
        HttpResp out;
        uint32_t t0 = millis();

        WiFiClient plain;
        WiFiClientSecure secure;
        Client *c = nullptr;
        if (tls) {
            secure.setInsecure();          // 公开行情接口, 与 PC 版一致地跳过证书校验
            secure.setTimeout(3);
            if (!secure.connect(host.c_str(), port, 7000)) return out;
            c = &secure;
        } else {
            if (!plain.connect(host.c_str(), port, 4000)) return out;
            c = &plain;
        }

        String req = "GET " + path + " HTTP/1.1\r\n";
        req += "Host: " + host + "\r\n";
        req += String("User-Agent: ") + _ua + "\r\n";
        req += "Accept: */*\r\n";
        req += "Accept-Language: zh-CN,zh;q=0.9\r\n";
        req += "Accept-Encoding: identity\r\n";     // 不要 gzip
        if (referer) { req += "Referer: "; req += referer; req += "\r\n"; }
        req += _keepAlive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";
        req += "\r\n";
        c->print(req);

        String raw;
        int cap = 8192;
        raw.reserve(cap);
        uint8_t buf[512];
        uint32_t lastData = millis();
        while (millis() - t0 < timeoutMs) {
            int n = c->available();
            if (n > 0) {
                if (n > (int)sizeof(buf)) n = sizeof(buf);
                int got = c->read(buf, n);
                if (got > 0) {
                    // 一次到位地扩容，避免每个 512B 分片都 realloc 一遍
                    int need = (int)raw.length() + got;
                    if (need > cap) {
                        cap = need + need / 2 + 256;
                        raw.reserve(cap);
                    }
                    raw.concat((const char *)buf, got);
                    lastData = millis();
                }
            } else {
                if (!c->connected() && raw.length() > 0) break;
                if (millis() - lastData > 2500) break;   // 空闲超时
                delay(2);
            }
        }
        c->stop();
        out.ms = millis() - t0;

        int sep = raw.indexOf("\r\n\r\n");
        if (sep < 0 || raw.length() < 12) {
            out.status = -1;
            out.body = raw;              // 便于调用方判断是否被劫持
            return out;
        }
        String head = raw.substring(0, sep);
        String body = raw.substring(sep + 4);
        int sp = head.indexOf(' ');
        if (sp > 0) out.status = head.substring(sp + 1, sp + 4).toInt();

        String lower = head;
        lower.toLowerCase();
        if (lower.indexOf("transfer-encoding: chunked") >= 0) {
            body = dechunk(body);
        } else {
            int cl = lower.indexOf("content-length:");
            if (cl >= 0) {
                long len = lower.substring(cl + 15).toInt();
                if (len >= 0 && len < (long)body.length()) body = body.substring(0, len);
            }
        }
        out.body = body;
        return out;
    }

    static String dechunk(const String &s) {
        String out;
        int i = 0;
        while (i < (int)s.length()) {
            int nl = s.indexOf("\r\n", i);
            if (nl < 0) break;
            long n = strtol(s.substring(i, nl).c_str(), nullptr, 16);
            if (n <= 0) break;
            int st = nl + 2;
            if (st >= (int)s.length()) break;
            out += s.substring(st, st + (int)n);
            i = st + (int)n + 2;
        }
        return out;
    }
};
