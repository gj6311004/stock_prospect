#pragma once
// ============================================================
// 正点原子 ATK ESP32S3 BOX 板级硬件驱动
//   XL9555 : 16bit I2C IO 扩展 (0x20) -> 背光 / 按键
//
// 引脚依据: 78/xiaozhi-esp32 main/boards/alientek/atk-dnesp32s3-box
// 本工程不用音频, 故不含 ES8311。
// ============================================================
#include <Arduino.h>
#include <Wire.h>

// ---------- 板级引脚定义 ----------
#define ATK_I2C_SDA        48
#define ATK_I2C_SCL        45

// XL9555
#define ATK_XL9555_ADDR    0x20
#define ATK_XL9555_INT     4

// XL9555 端口位 (P0.x)
#define XL_P_BACKLIGHT     7      // 背光 (高=亮)
#define XL_P_KEY1          4      // K1 输入
#define XL_P_KEY2          3      // K2 输入

// ---------- XL9555 寄存器 ----------
#define XL9555_INPUT0      0x00
#define XL9555_INPUT1      0x01
#define XL9555_OUTPUT0     0x02
#define XL9555_OUTPUT1     0x03
#define XL9555_CONFIG0     0x06   // 1 = 输入, 0 = 输出
#define XL9555_CONFIG1     0x07

class XL9555 {
public:
    void begin() {
        // 0x1B = 0001 1011 : P0.3/P0.4 输入(按键), P0.5/P0.7 输出
        writeReg(XL9555_CONFIG0, 0x1B);
        writeReg(XL9555_CONFIG1, 0xFE);
        setOutput(XL_P_BACKLIGHT, 1);     // 点亮背光
    }

    void setOutput(uint8_t bit, uint8_t level) {
        uint8_t reg = (bit < 8) ? XL9555_OUTPUT0 : XL9555_OUTPUT1;
        uint8_t idx = (bit < 8) ? bit : (bit - 8);
        uint8_t data = readReg(reg);
        data = (data & ~(1 << idx)) | (level << idx);
        writeReg(reg, data);
    }

    // 读取 P0.x 输入电平 (按键按下通常为低)
    bool readInput(uint8_t bit) {
        uint8_t reg = (bit < 8) ? XL9555_INPUT0 : XL9555_INPUT1;
        uint8_t idx = (bit < 8) ? bit : (bit - 8);
        return (readReg(reg) >> idx) & 0x01;
    }

    void backlight(bool on) { setOutput(XL_P_BACKLIGHT, on ? 1 : 0); }

    // 按键: 按下返回 true (低电平有效)
    bool key1Down() { return !readInput(XL_P_KEY1); }
    bool key2Down() { return !readInput(XL_P_KEY2); }

private:
    void writeReg(uint8_t reg, uint8_t val) {
        Wire.beginTransmission(ATK_XL9555_ADDR);
        Wire.write(reg);
        Wire.write(val);
        Wire.endTransmission();
    }
    uint8_t readReg(uint8_t reg) {
        Wire.beginTransmission(ATK_XL9555_ADDR);
        Wire.write(reg);
        Wire.endTransmission(false);
        Wire.requestFrom((uint8_t)ATK_XL9555_ADDR, (uint8_t)1);
        return Wire.available() ? Wire.read() : 0;
    }
};

extern XL9555 atk_io;
