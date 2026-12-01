# ATK ESP32S3 BOX · 股票前景分析器

把 `stock_prospect.py` 的**六维打分模型**移植到正点原子 ATK ESP32S3 BOX，
做成一台不依赖电脑的桌面股票看板。

> ⚠️ 量化打分与信息汇总工具，不是预测，不构成投资建议。

---

## 当前进度

| 里程碑 | 内容 | 状态 |
|---|---|:--:|
| **M0** | 点屏 + 背光 + WiFi 配网 + 明文 HTTP 抓腾讯行情 | ✅ 代码完成 |
| M1 | 日 K 线 + MA/回撤/波动率 + 趋势动量分 | 待做 |
| M2 | 东财财务/一致预期 + 完整六维打分 | 待做 |
| M3 | 中文字库 + 排名页/详情页 | 待做 |
| M4 | 板载网页全表 + CSV 下载 | 待做 |

M0 屏上显示 7 只标的的代码 / 现价 / 涨跌幅，用来验证整条链路。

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
3. 解压得到 `atkb-box-stock-16MB.bin`（整片）和 `dist/` 里的分文件固件。

---

## 烧录

两个 USB-C 口：**USB-SLAVE**（原生 USB Serial/JTAG，推荐）或 **UART**（CH343P）。
只需装很小的 esptool：`pip install esptool`。

> ⚠️ 先备份原厂固件：
> ```
> python -m esptool --chip esp32s3 -p COMx read-flash 0 0x1000000 atk-box-factory.bin
> ```

**整片刷（首次）**
```bash
python -m esptool --chip esp32s3 -p COMx erase-flash
python -m esptool --chip esp32s3 -p COMx write-flash 0x0 atkb-box-stock-16MB.bin
```

**只刷 app（保留 WiFi 配置）**
```bash
python -m esptool --chip esp32s3 -p COMx write-flash \
  0x0 bootloader.bin 0x8000 partitions.bin 0x10000 app-atkb-box.bin
```

若烧录失败：按住 BOOT 再按 RESET 进入下载模式。

---

## 使用

首次开机自动开热点 **`ATK-BOX-Stock`**，手机连上后访问 `192.168.4.1` 配网。

| 操作 | 功能 |
|---|---|
| K0 短按 | 立即刷新行情 |
| K0 长按 3 秒 | 清除 WiFi 配置并重启（重新配网） |
| 自动 | 每 60 秒刷新一次 |

---

## 设计要点

- **HTTP 优先，HTTPS 兜底**：三条数据源都支持明文 HTTP，单次 120–165ms；
  ESP32 上每次 TLS 握手要 1–2 秒 + 约 40KB 堆，200+ 请求扛不住。
  若返回体缺少 `v_` / `hq_str_` 特征串（被劫持），自动升级 HTTPS 重试。
- **强制 `Accept-Encoding: identity`**：避免收到 gzip 无法解压。
- **预留 PSRAM**：财务接口单只 84KB，后续用 ArduinoJson 的字段裁剪压到 6KB。

## 来源

- 板级引脚：`78/xiaozhi-esp32` main/boards/alientek/atk-dnesp32s3-box
- 屏幕/按键驱动复用自本机 `atkb-box-netradio` 工程（已验证）
- 打分模型移植自 `stock_prospect.py`
