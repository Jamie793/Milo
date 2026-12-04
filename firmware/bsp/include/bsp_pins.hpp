#pragma once

#include <cstdint>

#include "bsp_types.hpp"

namespace BSP::Pins {

// I2S0 INMP441 数字麦克风管脚定义（ESP32-S3 安全可用 IO，避开 Strapping/USB/PSRAM）
inline constexpr int MIC_I2S_PORT = 0;
inline constexpr PinId MIC_BCLK = 4; // SCK / BCLK
inline constexpr PinId MIC_WS = 5;   // WS / LRCLK
inline constexpr PinId MIC_DIN = 6;  // SD / DOUT

// I2S1 MAX98357A 数字功放管脚定义（与麦克风独立 I2S 控制器，支持同时收发）
inline constexpr int SPEAKER_I2S_PORT = 1;
inline constexpr PinId SPEAKER_BCLK = 15;     // BCLK
inline constexpr PinId SPEAKER_WS = 16;       // LRC / LRCLK
inline constexpr PinId SPEAKER_DOUT = 17;     // DIN (MCU DOUT -> MAX98357A DIN)
inline constexpr PinId SPEAKER_SD = PIN_NONE; // 可选 SD 关断脚，未接则保持 PIN_NONE

// 配网按键管脚定义（默认复用板载 BOOT 键 GPIO0，低电平有效；后续换管脚仅改此处）
inline constexpr PinId PROVISION_BUTTON = 0;
inline constexpr bool PROVISION_BUTTON_ACTIVE_LOW = true;

// 3.5" 320x480 TFT LCD (P035C013-CTP-FT6336U, ILI9488, MCU 8080 8-bit 并口)
// 硬件模式配置: IM2(Pin40)=0(GND), IM1(Pin39)=1(3.3V), IM0(Pin38)=1(3.3V) -> 8080 8-bit
// 硬件只写模式: RD(Pin12) 接 3.3V 上拉；VCC(Pin7) 与 IOVCC(Pin6) 均接 3.3V
inline constexpr uint16_t LCD_H_RES = 320;
inline constexpr uint16_t LCD_V_RES = 480;
inline constexpr PinId LCD_DB0 = 7;   // FPC Pin 17
inline constexpr PinId LCD_DB1 = 8;   // FPC Pin 18
inline constexpr PinId LCD_DB2 = 9;   // FPC Pin 19
inline constexpr PinId LCD_DB3 = 10;  // FPC Pin 20
inline constexpr PinId LCD_DB4 = 11;  // FPC Pin 21
inline constexpr PinId LCD_DB5 = 12;  // FPC Pin 22
inline constexpr PinId LCD_DB6 = 13;  // FPC Pin 23
inline constexpr PinId LCD_DB7 = 14;  // FPC Pin 24
inline constexpr PinId LCD_WR = 47;   // FPC Pin 11 (8080 写时钟 / PCLK，避开板载 RGB 灯 GPIO38/48)
inline constexpr PinId LCD_RS = 39;   // FPC Pin 10 (DC 数据/命令选择)
inline constexpr PinId LCD_CS = 40;   // FPC Pin 9  (片选，低有效)
inline constexpr PinId LCD_RST = 41;  // FPC Pin 15 (硬件复位，低有效)
inline constexpr PinId LCD_BL = 42;   // 背光 PWM/EN 控制脚（接外部背光驱动电路控制 LEDK）

// 电容触摸屏 FT6336U (I2C0, 7-bit 地址 0x38)
inline constexpr int TOUCH_I2C_PORT = 0;
inline constexpr uint8_t TOUCH_I2C_ADDR = 0x38;
inline constexpr PinId TOUCH_SDA = 1;  // Touch FPC Pin 3
inline constexpr PinId TOUCH_SCL = 2;  // Touch FPC Pin 4
inline constexpr PinId TOUCH_INT = 18; // Touch FPC Pin 2 (中断输出，低脉冲有效)
inline constexpr PinId TOUCH_RST = 21; // Touch FPC Pin 1 (复位，低有效)

} // namespace BSP::Pins
