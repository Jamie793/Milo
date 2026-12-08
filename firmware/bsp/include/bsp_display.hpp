#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include "lvgl.h"

#include "bsp_pins.hpp"
#include "bsp_types.hpp"

namespace BSP {

inline constexpr uint32_t DISPLAY_DEFAULT_PCLK_HZ = 40'000'000; // ESP32-S3 8080 硬件最大写时钟 (80MHz / 2 = 40MHz，整屏纯传输 ~7.7ms)
inline constexpr uint16_t DISPLAY_DEFAULT_DRAW_BUF_LINES = 24;  // 24 行内部 DMA SRAM 双缓冲 (15KB x 2 = 30KB，整屏 20 块)
inline constexpr uint32_t DISPLAY_DEFAULT_TOUCH_I2C_HZ = 400'000;
inline constexpr uint32_t DISPLAY_DEFAULT_TASK_STACK_BYTES = 9216;
inline constexpr int DISPLAY_DEFAULT_TASK_PRIORITY = 4;
inline constexpr int DISPLAY_DEFAULT_TASK_CORE = 1;
inline constexpr uint8_t DISPLAY_DEFAULT_BRIGHTNESS = 80;

enum class DisplayRotation : uint8_t {
    Deg0 = 0,   // 竖屏 320x480
    Deg90 = 1,  // 横屏 480x320
    Deg180 = 2, // 倒置竖屏 320x480
    Deg270 = 3, // 倒置横屏 480x320
};

/**
 * @brief Board-level configuration for P035C013-CTP-FT6336U (ILI9488 8-bit 8080 + FT6336U).
 */
struct DisplayConfig {
    uint16_t h_res = Pins::LCD_H_RES;
    uint16_t v_res = Pins::LCD_V_RES;
    uint32_t pclk_hz = DISPLAY_DEFAULT_PCLK_HZ;
    DisplayRotation rotation = DisplayRotation::Deg0;
    bool invert_color = false;
    bool backlight_active_high = true;
    uint8_t initial_brightness = DISPLAY_DEFAULT_BRIGHTNESS;

    uint16_t draw_buf_lines = DISPLAY_DEFAULT_DRAW_BUF_LINES;
    bool double_buffer = true;
    bool draw_buf_in_psram = false;

    std::array<PinId, 8> data_pins = {
        Pins::LCD_DB0,
        Pins::LCD_DB1,
        Pins::LCD_DB2,
        Pins::LCD_DB3,
        Pins::LCD_DB4,
        Pins::LCD_DB5,
        Pins::LCD_DB6,
        Pins::LCD_DB7,
    };
    PinId wr_pin = Pins::LCD_WR;
    PinId rs_pin = Pins::LCD_RS;
    PinId cs_pin = Pins::LCD_CS;
    PinId rst_pin = Pins::LCD_RST;
    PinId bl_pin = Pins::LCD_BL;

    bool enable_touch = true;
    int touch_i2c_port = Pins::TOUCH_I2C_PORT;
    uint8_t touch_i2c_addr = Pins::TOUCH_I2C_ADDR;
    uint32_t touch_i2c_hz = DISPLAY_DEFAULT_TOUCH_I2C_HZ;
    PinId touch_sda_pin = Pins::TOUCH_SDA;
    PinId touch_scl_pin = Pins::TOUCH_SCL;
    PinId touch_int_pin = Pins::TOUCH_INT;
    PinId touch_rst_pin = Pins::TOUCH_RST;

    uint32_t task_stack_bytes = DISPLAY_DEFAULT_TASK_STACK_BYTES;
    int task_priority = DISPLAY_DEFAULT_TASK_PRIORITY;
    int task_core = DISPLAY_DEFAULT_TASK_CORE;
};

class Display;

/**
 * @brief RAII 递归互斥锁守卫，用于在非 LVGL 任务中线程安全地操作 LVGL 控件。
 */
class DisplayLockGuard {
public:
    DisplayLockGuard(Display &display, uint32_t timeout_ms = UINT32_MAX) noexcept;
    ~DisplayLockGuard();

    DisplayLockGuard(const DisplayLockGuard &) = delete;
    DisplayLockGuard &operator=(const DisplayLockGuard &) = delete;
    DisplayLockGuard(DisplayLockGuard &&) = delete;
    DisplayLockGuard &operator=(DisplayLockGuard &&) = delete;

    [[nodiscard]] bool is_locked() const noexcept
    {
        return locked_;
    }

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return locked_;
    }

private:
    Display &display_;
    bool locked_ = false;
};

/**
 * @brief Board-level display + touch + LVGL 9.6 driver (ILI9488 8-bit 8080 + FT6336U over HAL).
 */
class Display {
public:
    Display();
    ~Display();

    Display(const Display &) = delete;
    Display &operator=(const Display &) = delete;
    Display(Display &&other) noexcept;
    Display &operator=(Display &&other) noexcept;

    [[nodiscard]] Status init(const DisplayConfig &config = DisplayConfig{});
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept;
    [[nodiscard]] bool lock(uint32_t timeout_ms = UINT32_MAX) noexcept;
    void unlock() noexcept;

    [[nodiscard]] Status set_brightness(uint8_t percent) noexcept;
    [[nodiscard]] lv_display_t *lv_display() const noexcept;
    [[nodiscard]] lv_indev_t *lv_touch_indev() const noexcept;

    void show_demo_screen();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace BSP
