#pragma once
// ============================================================
// 板载网页：全表浏览 + CSV 下载
//
// 为什么要有它：
//   320×240 的屏一屏只能看 7 行，而 PC 版能出 Excel。板子做不出 Excel，
//   但 WebServer 可以直接把 58 行全表推给手机浏览器，再给一个 CSV 下载，
//   Excel 打开就是一张表（CSV 带 BOM，Windows 中文不乱码）。
//
// 内存要点：
//   58 行 HTML 拼成一个大 String 要 20KB 以上，还容易把堆挤碎。
//   这里用 WebServer 的 chunked 模式，每 1.4KB 推一次，峰值只占一个缓冲区。
// ============================================================
#include <Arduino.h>
#include <WebServer.h>

struct WebRow {
    const char *name = "";
    const char *code = "";
    float total = NAN, px = NAN, pct = NAN;
    float dim[6] = {NAN, NAN, NAN, NAN, NAN, NAN};
};

class WebAdmin {
public:
    typedef int (*CountFn)();
    typedef void (*RowFn)(int i, WebRow &o);
    typedef const char *(*MetaFn)();          // 头部那行摘要

    void begin(CountFn c, RowFn r, MetaFn m) {
        _count = c;
        _row = r;
        _meta = m;

        _srv.on("/", [this]() { handleRoot(); });
        _srv.on("/data.csv", [this]() { handleCsv(); });
        _srv.onNotFound([this]() {
            _srv.sendHeader("Location", "/");
            _srv.send(302, "text/plain", "");
        });
        _srv.begin();
    }

    void loop() { _srv.handleClient(); }

private:
    WebServer _srv{80};
    CountFn _count = nullptr;
    RowFn _row = nullptr;
    MetaFn _meta = nullptr;
    String _buf;

    static void escape(String &s) {
        s.replace("&", "&amp;");
        s.replace("<", "&lt;");
        s.replace(">", "&gt;");
    }

    static const char *clsOf(float v) {
        if (isnan(v)) return "flat";
        if (v > 0.0005f) return "up";
        if (v < -0.0005f) return "down";
        return "flat";
    }

    void flush() {
        if (_buf.length()) {
            _srv.sendContent(_buf);
            _buf = "";
        }
    }

    void append(const char *s) {
        _buf += s;
        if (_buf.length() > 1400) flush();
    }

    void handleRoot() {
        _srv.setContentLength(CONTENT_LENGTH_UNKNOWN);
        _srv.send(200, "text/html; charset=utf-8", "");
        _buf.reserve(1600);

        append("<!DOCTYPE html><html lang='zh-CN'><head><meta charset='utf-8'>"
               "<meta name='viewport' content='width=device-width,initial-scale=1'>"
               "<title>股票前景 · ATK BOX</title><style>"
               "body{margin:0;background:#0e1116;color:#e6e8ea;"
               "font-family:-apple-system,'PingFang SC','Microsoft YaHei',sans-serif}"
               "header{padding:12px 14px;background:#14243d}"
               "h1{font-size:15px;margin:0;font-weight:600}"
               ".sub{font-size:12px;color:#98a0ab;margin-top:5px;line-height:1.6}"
               ".sub a{color:#6da8e8;text-decoration:none}"
               "table{width:100%;border-collapse:collapse;font-size:12.5px}"
               "th,td{padding:7px 5px;text-align:right;white-space:nowrap}"
               "th{color:#8b9099;font-weight:500;background:#141922;"
               "border-bottom:1px solid #262c37;font-size:11.5px}"
               "td.l,th.l{text-align:left}"
               "tbody tr{border-bottom:1px solid #1a1f27}"
               ".rk{color:#5f6672;font-size:11px}"
               ".nm{font-weight:600}"
               ".cd{color:#6b7280;font-size:10.5px}"
               ".up{color:#e8433f}.down{color:#1ea564}.flat{color:#c2c7ce}"
               ".sc{font-weight:700}"
               "footer{padding:12px 14px 28px;color:#6b7280;font-size:11.5px;line-height:1.7}"
               "</style></head><body><header><h1>股票前景 · 六维打分</h1><div class='sub'>");

        if (_meta) {
            // 这段由固件自己拼，不含用户数据，不需要转义（里面有 <a> 标签）
            _buf += _meta();
        }
        append("</div></header><table><thead><tr>"
               "<th class='l'>#</th><th class='l'>名称</th><th>综合</th>"
               "<th>成长</th><th>盈利</th><th>质量</th><th>估值</th>"
               "<th>趋势</th><th>赛道</th><th>涨跌</th><th>现价</th>"
               "</tr></thead><tbody>");

        int n = _count ? _count() : 0;
        for (int i = 0; i < n; i++) {
            WebRow r;
            _row(i, r);

            char cell[96];
            snprintf(cell, sizeof(cell), "<tr><td class='l rk'>%d</td>", i + 1);
            _buf += cell;

            String nm(r.name ? r.name : "");
            escape(nm);
            _buf += "<td class='l'><span class='nm'>";
            _buf += nm;
            _buf += "</span><br><span class='cd'>";
            _buf += (r.code ? r.code : "");
            _buf += "</span></td>";

            if (isnan(r.total)) {
                _buf += "<td class='sc flat'>--</td>";
            } else {
                snprintf(cell, sizeof(cell), "<td class='sc %s'>%.1f</td>",
                         r.total >= 70 ? "up" : (r.total >= 60 ? "" : "flat"), r.total);
                _buf += cell;
            }

            for (int d = 0; d < 6; d++) {
                if (isnan(r.dim[d])) {
                    _buf += "<td class='flat'>--</td>";
                } else {
                    snprintf(cell, sizeof(cell), "<td>%.0f</td>", r.dim[d]);
                    _buf += cell;
                }
            }

            if (isnan(r.pct)) {
                _buf += "<td class='flat'>--</td><td class='flat'>--</td></tr>";
            } else {
                snprintf(cell, sizeof(cell), "<td class='%s'>%+.1f%%</td>", clsOf(r.pct), r.pct);
                _buf += cell;
                snprintf(cell, sizeof(cell), "<td class='%s'>%.2f</td>", clsOf(r.pct), r.px);
                _buf += cell;
                _buf += "</tr>";
            }
            if (_buf.length() > 1400) flush();
        }

        append("</tbody></table><footer>"
               "综合分权重：成长 22% · 趋势 20% · 盈利 15% · 估值 15% · 赛道 15% · 质量 13%<br>"
               "缺失维度自动剔除并归一化权重。ST 股综合分封顶 54。<br>"
               "涨红跌绿。数据来自腾讯行情与东方财富，仅供研究，不构成投资建议。<br>"
               "<a href='/data.csv' style='color:#6da8e8'>下载 CSV（Excel 可直接打开）</a>"
               "</footer></body></html>");
        flush();
        _srv.sendContent("");            // 结束 chunked
    }

    void handleCsv() {
        _srv.setContentLength(CONTENT_LENGTH_UNKNOWN);
        _srv.sendHeader("Content-Disposition", "attachment; filename=stock_prospect.csv");
        _srv.send(200, "text/csv; charset=utf-8", "");
        _buf.reserve(1600);

        // BOM：没有它 Excel 会按 GBK 解，中文全乱
        append("\xEF\xBB\xBF");
        append("排名,代码,名称,综合分,成长,盈利,质量,估值,趋势,赛道,涨跌%,现价\n");

        int n = _count ? _count() : 0;
        char line[220];
        for (int i = 0; i < n; i++) {
            WebRow r;
            _row(i, r);

            char num[7][12];
            const float v[7] = {r.total, r.dim[0], r.dim[1], r.dim[2],
                                r.dim[3], r.dim[4], r.dim[5]};
            for (int k = 0; k < 7; k++) {
                if (isnan(v[k])) strcpy(num[k], "");
                else snprintf(num[k], sizeof(num[k]), "%.1f", v[k]);
            }

            // 名称里可能有逗号，用引号包起来
            snprintf(line, sizeof(line),
                     "%d,%s,\"%s\",%s,%s,%s,%s,%s,%s,%s,%.2f,%.2f\n",
                     i + 1, r.code ? r.code : "", r.name ? r.name : "",
                     num[0], num[1], num[2], num[3], num[4], num[5], num[6],
                     isnan(r.pct) ? 0.0f : r.pct, isnan(r.px) ? 0.0f : r.px);
            _buf += line;
            if (_buf.length() > 1400) flush();
        }
        flush();
        _srv.sendContent("");
    }
};
