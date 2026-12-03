#pragma once
// ============================================================
// 板载网页：全表浏览 + CSV 下载 + 标的池增删
//
// 为什么要有它：
//   320×240 的屏一屏只能看 7 行，而 PC 版能出 Excel。板子做不出 Excel，
//   但 WebServer 可以直接把全表推给手机浏览器，再给一个 CSV 下载，
//   Excel 打开就是一张表（CSV 带 BOM，Windows 中文不乱码）。
//
// 增删为什么放在这：
//   标的池存在 LittleFS 的 /watchlist.txt 里，浏览器改完立刻落盘。
//   真去改代码再重编译、再插 USB 刷固件，为的只是加一只股票，太不划算。
//
// 内存要点：
//   200 行 HTML 拼成一个大 String 要 60KB 以上，还容易把堆挤碎。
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
    // 添加：入参是用户输入（"600893" / "sh600893"），返回 0=成功
    typedef int (*AddFn)(const char *input, char *msg, int msgLen);
    typedef bool (*DelFn)(const char *sym);
    // 抓取计划：直接把一整段 <div class='plan'>…</div> 追加进缓冲。
    // 内容由固件侧算（要读缓存头判断新鲜度），这里只负责拼进页面。
    typedef void (*PlanFn)(String &out);

    void begin(CountFn c, RowFn r, MetaFn m, AddFn a, DelFn d, PlanFn p = nullptr) {
        _count = c;
        _row = r;
        _meta = m;
        _add = a;
        _del = d;
        _plan = p;

        _srv.on("/", [this]() { handleRoot(); });
        _srv.on("/data.csv", [this]() { handleCsv(); });
        _srv.on("/add", [this]() { handleAdd(); });
        _srv.on("/del", [this]() { handleDel(); });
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
    AddFn _add = nullptr;
    DelFn _del = nullptr;
    PlanFn _plan = nullptr;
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

    // 操作结果页：3 秒后自动回列表，也可以手动点
    void sendResult(bool ok, const char *msg) {
        String m(msg ? msg : "");
        escape(m);
        String html;
        html.reserve(1200);
        html += "<!DOCTYPE html><html lang='zh-CN'><head><meta charset='utf-8'>"
                "<meta name='viewport' content='width=device-width,initial-scale=1'>"
                "<meta http-equiv='refresh' content='4;url=/'>"
                "<title>股票前景</title><style>"
                "body{margin:0;background:#0e1116;color:#e6e8ea;font-family:-apple-system,"
                "'PingFang SC','Microsoft YaHei',sans-serif;display:flex;align-items:center;"
                "justify-content:center;height:100vh}"
                ".c{padding:22px;max-width:320px;text-align:center}"
                ".t{font-size:16px;font-weight:600;margin-bottom:10px}"
                ".t.ok{color:#3ec98a}.t.bad{color:#e8b03f}"
                ".s{font-size:12.5px;color:#98a0ab;line-height:1.8}"
                "a{color:#6da8e8;text-decoration:none;font-size:13px;display:inline-block;margin-top:16px}"
                "</style></head><body><div class='c'>";
        html += ok ? "<div class='t ok'>" : "<div class='t bad'>";
        html += m;
        html += "</div><div class='s'>";
        html += ok ? "正在后台重算，稍后返回列表查看。" : "没有改动，返回列表。";
        html += "<br>新增的股票首次要拉 K 线和财报，可能要几十秒才出分。";
        html += "</div><a href='/'>← 返回列表</a></div></body></html>";
        _srv.send(200, "text/html; charset=utf-8", html);
    }

    void handleAdd() {
        String code = _srv.arg("code");
        code.trim();
        char msg[96] = {0};
        if (!code.length()) {
            sendResult(false, "请输入股票代码");
            return;
        }
        int rc = _add ? _add(code.c_str(), msg, sizeof(msg)) : 9;
        sendResult(rc == 0, msg[0] ? (const char *)msg : (rc == 0 ? "已添加" : "添加失败"));
    }

    void handleDel() {
        String sym = _srv.arg("s");
        sym.trim();
        if (!sym.length() || !_del) {
            sendResult(false, "参数缺失");
            return;
        }
        bool ok = _del(sym.c_str());
        sendResult(ok, ok ? "已删除" : "没删掉，可能正在重算，稍后再试");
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
               "form.add{display:flex;gap:6px;margin-top:10px}"
               "form.add input{flex:1;min-width:0;padding:8px 10px;border-radius:6px;"
               "border:1px solid #2b3441;background:#0d1219;color:#e6e8ea;font-size:13px}"
               "form.add input:focus{outline:0;border-color:#3f7fd8}"
               "form.add button{padding:8px 14px;border:0;border-radius:6px;"
               "background:#2f6fd0;color:#fff;font-size:13px;font-weight:600}"
               ".tip{font-size:11px;color:#6b7280;margin-top:6px;line-height:1.6}"
               "table{width:100%;border-collapse:collapse;font-size:12.5px}"
               "th,td{padding:7px 5px;text-align:right;white-space:nowrap}"
               "th{color:#8b9099;font-weight:500;background:#141922;"
               "border-bottom:1px solid #262c37;font-size:11.5px}"
               "td.l,th.l{text-align:left}"
               "tbody tr{border-bottom:1px solid #1a1f27}"
               ".rk{color:#5f6672;font-size:11px}"
               ".nm{font-weight:600}"
               ".cd{color:#6b7280;font-size:10.5px}"
               "a.del{color:#7a4a4a;text-decoration:none;font-size:15px;"
               "padding:0 2px 0 7px;font-weight:400}"
               ".up{color:#e8433f}.down{color:#1ea564}.flat{color:#c2c7ce}"
               ".sc{font-weight:700}"
               "footer{padding:12px 14px 28px;color:#6b7280;font-size:11.5px;line-height:1.7}"
               "footer a{color:#6da8e8;text-decoration:none}"
               ".plan{margin:0 14px 10px;padding:9px 10px;background:#111823;"
               "border:1px solid #232c3a;border-radius:8px}"
               ".ph{font-size:12.5px;color:#dfe3e8;font-weight:600;margin-bottom:2px;line-height:1.7}"
               ".pv{color:#6da8e8;font-weight:700}"
               ".pw{color:#e8b03f}"
               "table.pt{width:100%;border-collapse:collapse;font-size:11.5px;margin-top:6px}"
               "table.pt td{padding:3px 4px;border-bottom:1px solid #1a1f27;"
               "color:#98a0ab;text-align:left;white-space:normal}"
               "table.pt td.n{color:#dfe3e8;text-align:right;white-space:nowrap;"
               "padding-right:9px;font-variant-numeric:tabular-nums}"
               "table.pt td.s{color:#7c8491;font-size:11px}"
               "table.pt span.s{color:#6b7280;font-size:10.5px}"
               ".pn{font-size:11px;color:#6b7280;margin-top:7px;line-height:1.65}"
               "</style></head><body><header><h1>股票前景 · 六维打分</h1><div class='sub'>");

        if (_meta) {
            // 这段由固件自己拼，不含用户数据，不需要转义（里面有 <a> 标签）
            _buf += _meta();
        }

        append("</div><form class='add' action='/add' method='get'>"
               "<input name='code' placeholder='输入代码，如 600893' maxlength='8'"
               " inputmode='numeric' autocomplete='off'>"
               "<button type='submit'>添加</button></form>"
               "<div class='tip'>加/删直接写进闪存，重启不丢；名称里的 × 就是删除。</div>"
               "</header>");

        // 抓取计划：这一刷会重抓什么、会命中什么缓存，全在这里说清
        // 先把已有缓冲推出去，再拼这 1~2KB，避免 _buf 在半满状态下反复扩容
        if (_plan) {
            flush();
            _buf += "<div class='plan'>";
            _plan(_buf);
            _buf += "</div>";
            flush();          // 这段比 1400 的阈值大，单独推一次
        }

        append("<table><thead><tr>"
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
            _buf += "</span><a class='del' href='/del?s=";
            _buf += (r.code ? r.code : "");
            _buf += "' onclick=\"return confirm('从列表里删除这只？')\">×</a><br>"
                    "<span class='cd'>";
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
               "<a href='/data.csv'>下载 CSV（Excel 可直接打开）</a>"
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
