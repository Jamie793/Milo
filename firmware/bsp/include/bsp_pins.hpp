#pragma once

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

} // namespace BSP::Pins
