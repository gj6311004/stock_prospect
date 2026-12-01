# ATK ESP32S3 BOX · 股票前景分析器

把 `stock_prospect.py` 的**六维打分模型**移植到正点原子 ATK ESP32S3 BOX，
做成一台不依赖电脑的桌面股票看板。

> ⚠️ 量化打分与信息汇总工具，不是预测，不构成投资建议。

---

## 当前进度

| 里程碑 | 内容 | 状态 |
|---|---|:--:|
| **M0** | 点屏 + 背光 + WiFi 配网 + 明文 HTTP 抓腾讯行情 | ✅ |
| **M1** | 日 K 线 + MA/回撤/波动率 + 趋势动量分 + 中文排名表 | ✅ |
| **M2** | 东财财务/一致预期/估值 + 完整六维打分 | ✅ |
| **M2.1** | LittleFS 日缓存：二次刷新从 2 分钟降到几秒 | ✅ |
| **M3** | 个股详情页（六维条形图 + 评级） | ✅ |
| **M4** | 板载网页全表 + CSV 下载 | ✅ |

当前屏幕：58 只标的按**综合分**降序，7 行/页，列为 名称 / 评分 / 涨跌 / 现价。
六维分数与 PC 版 `stock_prospect.py` 逐位一致（`tools/verify_six.py` 交叉验证 58 只，最大分差 0.0000）。

### 一次刷新要多久

| 场景 | 请求数 | 耗时 |
|---|--:|--:|
| 首次开机 / 换了一天 | 235 | 约 2 分钟 |
| 当天第二次之后（缓存命中） | 1 | **2–3 秒** |
| 交易时段内（K 线必须重抓） | 59 | 约 15 秒 |
| 按住 K0 1 秒强制重抓 | 235 | 约 2 分钟 |

财务数据按季度才变，所以只有财报、行业标签、东财 PEG 走缓存；PE/PB/现价每次都用实时快照，
估值维度不会因为缓存而失真。

---

## 硬件

| 项目 | 值 |
|---|---|
| 模组 | ATK-MWS3S (ESP32-S3R8, 16MB Flash + 8MB Octal PSRAM) |
| 屏幕 | 320×240 ST7789，8 位 i8080 并口 |
| IO 扩展 | XL9555 (I2C 0x20)：背光 P0.7 / K1 P0.4 / K2 P0.3 |
| 按键 | K0 = BOOT (GPIO0) |

> 正点原子 BOX 有多个硬件版本，引脚不同、固件不能通用。
> 本工程对应 **320×240 i8080 并口屏 + I2C 48/45** 这一套。

引脚映射见 `include/lgfx.h` 与 `include/atk_hardware.h`。

---

## 编译（GitHub 云端，本机零安装）

本机**不需要** PlatformIO / ESP-IDF：

1. push 到 GitHub，进入 **Actions** 标签页等 `Build Stock Analyzer Firmware` 跑完（首次约 6–10 分钟）。
2. 打开该次运行，在页面底部 **Artifacts** 下载 `atkb-box-stock-firmware`。
3. 解压得到两组文件：

| 文件 | 大小 | 用途 |
|---|--:|---|
| `app-atkb-box.bin` | 1.6MB | **日常升级**，从 `0x20000` 刷，保留 WiFi 配置与缓存 |
| `atkb-box-stock-merged.bin` | 1.7MB | 一键全刷（bootloader + 分区表 + app），会清掉 WiFi 配置 |
| `bootloader.bin` / `partitions.bin` | 19K / 3K | 分文件烧录时用 |

---

## 烧录

两个 USB-C 口：**USB-SLAVE**（原生 USB Serial/JTAG，推荐）或 **UART**（CH343P）。
只需装很小的 esptool：`pip install esptool`。

> ⚠️ 先备份原厂固件：
> ```
> python -m esptool --chip esp32s3 -p COMx read-flash 0 0x1000000 atk-box-factory.bin
> ```

**只刷 app（日常升级，保留 WiFi 配置与缓存）**
```bash
python -m esptool --chip esp32s3 -p COMx write-flash 0x20000 app-atkb-box.bin
```

**合并固件（换分区表、或想从零开始）**
```bash
python -m esptool --chip esp32s3 -p COMx erase-flash
python -m esptool --chip esp32s3 -p COMx write-flash 0x0 atkb-box-stock-merged.bin
```

> 合并固件虽然叫 merged，但 esptool 只写到最后一个输入的末尾（约 1.7MB），
> 不会真写满 16MB。其中 NVS 那段是 0xFF 填充，所以刷它会**清掉 WiFi 配置**；
> 分区表没变，所以它也**不会动 littlefs 里已有的缓存**。

> app 起始从 `0x10000` 改成了 **`0x20000`**：自定义分区表里多了 `phy_init`
> （射频校准，占 `0x10000–0x10FFF`），而 ESP-IDF 要求 app 偏移按 64KB 对齐，
> 所以下一个可用边界是 `0x20000`，中间 60KB 是对齐留白。

若烧录失败：按住 BOOT 再按 RESET 进入下载模式。

## 分区表（16MB）

| 偏移 | 分区 | 大小 | 用途 |
|---|---|---|---|
| `0x0000` | bootloader | 32KB | 二级引导 |
| `0x8000` | partition table | 4KB | 分区表本体 |
| `0x9000` | `nvs` | 20KB | WiFi 账号、自选股 |
| `0xE000` | `otadata` | 8KB | 启动槽记录（为将来 OTA 预留） |
| `0x10000` | `phy_init` | 4KB | 射频校准数据 |
| `0x11000` | *(留白)* | 60KB | 64KB 对齐空洞 |
| `0x20000` | `app0` | 6MB | 应用程序 |
| `0x620000` | `littlefs` | 9.9MB | 财务事实与日K 缓存（58 只 × 2 文件 ≈ 145KB） |

默认的 `default_8MB.csv` 模板只给 app 3.19MB，16MB 里有近 13MB 从没被用过。

---

## 使用

首次开机自动开热点 **`ATK-BOX-Stock`**，手机连上后访问 `192.168.4.1` 配网。

| 操作 | 功能 |
|---|---|
| K0 短按 | 增量刷新（有缓存时 2–3 秒，底部有进度条） |
| K0 按住 1 秒 | 强制重抓全部数据（约 2 分钟） |
| K0 长按 3 秒 | 清除 WiFi 配置并重启（重新配网） |
| K1 短按 | 下一页 |
| K2 短按 | 上一页 |
| K1 长按 | 进入个股详情页 |
| 详情页 K1 / K2 | 下一只 / 上一只 |
| 详情页 K0 | 返回排名表（回到原来那一页） |

### 详情页

上半是名称 / 现价 / 涨跌，中间六条 0–100 横向条形图（成长 / 盈利 / 质量 / 估值 / 趋势 / 赛道），
底部是综合分 + 评级（A / B+ / B / C / D）+ 名次，页脚给出 60 日涨幅与最大回撤——
动量分的原始输入一目了然。

### 板载网页

开机后屏幕第二行是 `网页 http://192.168.x.x`，手机连同一个 WiFi 打开即可：

| 路径 | 内容 |
|---|---|
| `/` | 58 行全表：综合分 + 六维 + 涨跌 + 现价，涨红跌绿，适配手机 |
| `/data.csv` | CSV 下载，带 BOM，Excel 直接打开不乱码 |

网页只读内存里的结果，不触发抓取，所以打不打开都不影响刷新。

---

## 数据与算法

| 数据 | 源 | 协议 |
|---|---|---|
| 行情快照（含 PE/PB） | 腾讯 `qt.gtimg.cn` | 明文 HTTP |
| 日 K 线（320 根） | 新浪 `money.finance.sina.com.cn` → 东财 `push2his` | 明文 HTTP |
| 财务指标（20 期） | 东财 `RPT_F10_FINANCE_MAINFINADATA` | 明文 HTTP |
| 一致预期 + 行业概念 | 东财 `RPT_WEB_RESPREDICT` | 明文 HTTP |
| 估值（PEG/PE/PB） | 东财 `RPT_VALUEANALYSIS_DET` | 明文 HTTP |
| 基准 | 沪深300 `sh000300` 近 60 日涨幅 | 明文 HTTP |

### 六维权重

| 维度 | 权重 | 主要输入 |
|---|:--:|---|
| 成长性 | 0.22 | 净利同比 32% / 一致预期增速 28% / 营收同比 22% / 营收3年CAGR 18% |
| 趋势动量 | 0.20 | 均线结构 30% / 近60日 25% / 年初至今 25% / 回撤 20%，再按相对沪深300强弱 ±2/±4 |
| 盈利能力 | 0.15 | ROE 45% / 毛利率 30% / 净利率 25% |
| 估值 | 0.15 | PE 50% / PEG 30% / PB 20%，再按组内 PE/PB 分位 ±6/±4 |
| 赛道景气 | 0.15 | 129 条行业/概念关键词命中，行业命中 +3，命中越多加成收敛 |
| 财务质量 | 0.13 | 资产负债率 50% / 现金流质量 30% / 流动比率 25% |

缺失维度自动剔除并归一化权重（与 PC 版 `wavg` 一致）。ST/*ST 综合分强制压到 54 以下。

分段映射表、权重、兜底顺序全部与 Python 版逐行对齐，`tools/verify_six.py` 可随时回归。

---

## 设计要点

- **HTTP 优先，HTTPS 兜底**：三条数据源都支持明文 HTTP，单次 120–165ms；
  ESP32 上每次 TLS 握手要 1–2 秒 + 约 40KB 堆，200+ 请求扛不住。
  若返回体缺少 `v_` / `hq_str_` 特征串（被劫持），自动升级 HTTPS 重试。
- **K 线不走腾讯**：`web.ifzq.gtimg.cn` 明文请求会 302 跳转，所以主源换成新浪，
  东财做备用，两个都是明文。
- **中文用库自带的 `efontCN_16`，不自己造字库**：LovyanGFX 内置的 `fonts::efontCN_16`
  源自 [/efont/](http://kanji.zinbun.kyoto-u.ac.jp/~yasuoka/ftp/fonts/) 电子字体开放实验室
  （2000–2003，BSD 类许可），7545 个字形，GB2312 的 6763 汉字全覆盖，u8g2 压缩格式
  存 Flash 占 318KB。链接器只保留被引用的那一个变体，其余 19 个不会进固件。
- **GBK → UTF-8 在入口转一次**：腾讯/新浪/东财返回的股票名是 GBK，而 efont 按 Unicode
  索引。`include/gbk2uni.h` 是 126×191 的直查表（21791 项有效，47KB 驻 Flash），
  由 `tools/gen_gbk_table.py` 生成并随仓库提交。转换后全链路只认 UTF-8，
  源码里的中文常量也不必再转 GBK 转义。
- **强制 `Accept-Encoding: identity`**：避免收到 gzip 无法解压。
- **财务接口靠 `columns=` 裁剪，不靠客户端过滤**：`columns=ALL` 单只 84KB（20 期 × 165 字段），
  只取 13 个字段后 7.5KB，连 ArduinoJson 的解析内存一起省下来了。
- **PEG 单独取一次估值接口**：东财的 `PEG_CAR` 与「PE ÷ 净利3年CAGR」并不相等
  （603019 实测 2.74 vs 3.24），推算会有偏差，所以不省这一次请求。
- **排序列名各表不同**：财务表用 `REPORT_DATE`，估值表只有 `TRADE_DATE`。传错会返回
  `REPORT_DATE排序列不存在` 且 PEG 一直为空——这个坑让整段估值维度差了 12 分。
- **缓存只存"不随行情变的事实"**：`em_fin.h` 因此拆成 `FinFacts`（可落盘）和
  `factsToMetrics()`（每次用实时 PE/PB 重算）。若把 PE/PB 一起缓存，价格一动估值维度就错了。
- **三接口全成功才落盘**：部分成功不写缓存，避免把一次瞬时故障锁死一整天；但本次能用的部分照用。
- **日期来自 NTP，取不到就不信任缓存**：`todayKey()` 返回 0 时缓存全部失效，退化成全量抓取。
  宁可慢，不可用错数据。
- **交易时段内 K 线强制重抓**：当日那根 K 线还在变，缓存会让趋势分滞后一天。
- **`LittleFS.begin()` 的分区标签**：Arduino 默认按 `spiffs` 找分区，而本工程分区名叫
  `littlefs`，必须显式传第 4 个参数，否则挂载失败、缓存静默失效。
- **网页用 chunked 推流**：58 行 HTML 拼成一个大 String 要 20KB 以上且容易碎堆，
  改成每 1.4KB `sendContent()` 一次，峰值只占一个缓冲区。

## 来源

- 板级引脚：`78/xiaozhi-esp32` main/boards/alientek/atk-dnesp32s3-box
- 屏幕/按键驱动复用自本机 `atkb-box-netradio` 工程（已验证）
- 打分模型移植自 `stock_prospect.py`
