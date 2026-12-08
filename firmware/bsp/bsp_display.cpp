#include "bsp_display.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <span>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "hal_gpio.hpp"
#include "hal_i2c.hpp"
#include "hal_i80.hpp"
#include "hal_log.hpp"
#include "hal_pwm.hpp"

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM
extern "C" {

void lv_mem_init(void) {}
void lv_mem_deinit(void) {}

lv_mem_pool_t lv_mem_add_pool([[maybe_unused]] void *mem, [[maybe_unused]] size_t bytes)
{
    return nullptr;
}

void lv_mem_remove_pool([[maybe_unused]] lv_mem_pool_t pool) {}

void *lv_malloc_core(size_t size)
{
    if (void *ptr = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); ptr != nullptr) {
        return ptr;
    }
    return heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void *lv_realloc_core(void *p, size_t new_size)
{
    if (void *ptr = heap_caps_realloc(p, new_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ptr != nullptr) {
        return ptr;
    }
    return heap_caps_realloc(p, new_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void lv_free_core(void *p)
{
    heap_caps_free(p);
}

void lv_mem_monitor_core([[maybe_unused]] lv_mem_monitor_t *mon_p) {}

lv_result_t lv_mem_test_core(void)
{
    return LV_RESULT_OK;
}

} // extern "C"
#endif

namespace BSP {

namespace {

constexpr const char *TAG = "BSP_DISPLAY";

constexpr uint8_t CMD_SWRESET = 0x01;
constexpr uint8_t CMD_SLPOUT = 0x11;
constexpr uint8_t CMD_INVOFF = 0x20;
constexpr uint8_t CMD_INVON = 0x21;
constexpr uint8_t CMD_DISPON = 0x29;
constexpr uint8_t CMD_CASET = 0x2A;
constexpr uint8_t CMD_PASET = 0x2B;
constexpr uint8_t CMD_RAMWR = 0x2C;
constexpr uint8_t CMD_MADCTL = 0x36;
constexpr uint8_t CMD_COLMOD = 0x3A;

constexpr uint8_t FT6336U_REG_TD_STATUS = 0x02;
constexpr uint8_t FT6336U_REG_CHIP_ID = 0xA3;
constexpr uint8_t FT6336U_REG_VENDOR_ID = 0xA8;

constexpr uint32_t LVGL_MIN_DELAY_MS = 1;
constexpr uint32_t LVGL_MAX_DELAY_MS = 15;
constexpr uint32_t LVGL_REFR_PERIOD_MS = 15;
constexpr uint32_t LVGL_INDEV_PERIOD_MS = 10;

struct InitCmd {
    uint8_t cmd;
    std::array<uint8_t, 16> data;
    uint8_t len;
    uint16_t delay_ms;
};

constexpr std::array ILI9488_INIT_SEQ = {
    InitCmd{CMD_SWRESET, {}, 0, 120},
    InitCmd{0xE0, {0x00, 0x03, 0x09, 0x08, 0x16, 0x0A, 0x3F, 0x78, 0x4C, 0x09, 0x0A, 0x08, 0x16, 0x1A, 0x0F}, 15, 0},
    InitCmd{0xE1, {0x00, 0x16, 0x19, 0x03, 0x0F, 0x05, 0x32, 0x45, 0x46, 0x04, 0x0E, 0x0D, 0x35, 0x37, 0x0F}, 15, 0},
    InitCmd{0xC0, {0x17, 0x15}, 2, 0},
    InitCmd{0xC1, {0x41}, 1, 0},
    InitCmd{0xC5, {0x00, 0x12, 0x80}, 3, 0},
    InitCmd{CMD_COLMOD, {0x55}, 1, 0},
    InitCmd{0xB0, {0x00}, 1, 0},
    InitCmd{0xB1, {0xA0}, 1, 0},
    InitCmd{0xB4, {0x02}, 1, 0},
    InitCmd{0xB6, {0x02, 0x02, 0x3B}, 3, 0},
    InitCmd{0xE9, {0x00}, 1, 0},
    InitCmd{0xF7, {0xA9, 0x51, 0x2C, 0x82}, 4, 0},
};

struct DrawBufDeleter {
    void operator()(void *ptr) const noexcept
    {
        HAL::I80Bus::free_draw_buffer(ptr);
    }
};

using DrawBufPtr = std::unique_ptr<void, DrawBufDeleter>;

struct TouchPoint {
    bool pressed = false;
    uint16_t x = 0;
    uint16_t y = 0;
};

[[nodiscard]] constexpr Status from_hal_status(HAL::Status status) noexcept
{
    switch (status) {
    case HAL::Status::Ok:
        return Status::Ok;
    case HAL::Status::InvalidArg:
        return Status::InvalidArg;
    case HAL::Status::InvalidState:
        return Status::InvalidState;
    case HAL::Status::NoMem:
        return Status::NoMem;
    case HAL::Status::Timeout:
        return Status::Timeout;
    case HAL::Status::IoError:
        return Status::IoError;
    case HAL::Status::Failed:
    default:
        return Status::Failed;
    }
}

[[nodiscard]] constexpr uint8_t madctl_for_rotation(DisplayRotation rotation) noexcept
{
    switch (rotation) {
    case DisplayRotation::Deg0:
        return 0x48; // MX | BGR
    case DisplayRotation::Deg90:
        return 0x28; // MV | BGR
    case DisplayRotation::Deg180:
        return 0x88; // MY | BGR
    case DisplayRotation::Deg270:
        return 0xE8; // MX | MY | MV | BGR
    default:
        return 0x48;
    }
}

[[nodiscard]] TouchPoint map_touch_rotation(uint16_t raw_x,
                                            uint16_t raw_y,
                                            uint16_t panel_h_res,
                                            uint16_t panel_v_res,
                                            DisplayRotation rotation) noexcept
{
    const uint16_t cx = std::min<uint16_t>(raw_x, panel_h_res - 1U);
    const uint16_t cy = std::min<uint16_t>(raw_y, panel_v_res - 1U);

    switch (rotation) {
    case DisplayRotation::Deg0:
        return TouchPoint{.pressed = true, .x = cx, .y = cy};
    case DisplayRotation::Deg90:
        return TouchPoint{
            .pressed = true,
            .x = cy,
            .y = static_cast<uint16_t>((panel_h_res - 1U) - cx),
        };
    case DisplayRotation::Deg180:
        return TouchPoint{
            .pressed = true,
            .x = static_cast<uint16_t>((panel_h_res - 1U) - cx),
            .y = static_cast<uint16_t>((panel_v_res - 1U) - cy),
        };
    case DisplayRotation::Deg270:
        return TouchPoint{
            .pressed = true,
            .x = static_cast<uint16_t>((panel_v_res - 1U) - cy),
            .y = cx,
        };
    default:
        return TouchPoint{.pressed = true, .x = cx, .y = cy};
    }
}

[[nodiscard]] uint32_t lvgl_tick_ms() noexcept
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

} // namespace

struct Display::Impl {
    DisplayConfig config{};
    uint16_t width = Pins::LCD_H_RES;
    uint16_t height = Pins::LCD_V_RES;

    HAL::I80Bus lcd_bus;
    HAL::GpioOutput lcd_rst;
    HAL::PwmChannel backlight;

    HAL::I2cMaster touch_i2c;
    HAL::GpioOutput touch_rst;
    HAL::GpioInput touch_int;

    DrawBufPtr draw_buf_1;
    DrawBufPtr draw_buf_2;
    lv_display_t *lv_disp = nullptr;
    lv_indev_t *lv_touch = nullptr;
    SemaphoreHandle_t mutex = nullptr;
    TaskHandle_t task_handle = nullptr;
    std::atomic<bool> stop_requested{false};
    std::atomic<uint32_t> flush_count{0};
    // Lightweight perf counters (accessed only from lvgl_task)
    int64_t perf_window_start_us = 0;
    uint32_t perf_frames = 0;
    uint32_t perf_flushes = 0;
    uint64_t perf_pixels = 0;
    uint64_t perf_flush_cb_us = 0;
    uint64_t perf_handler_us = 0;
    uint32_t perf_handler_max_us = 0;
    uint32_t perf_touch_reads = 0;
    uint64_t perf_touch_us = 0;
    bool initialized = false;

    [[nodiscard]] Status init_lcd_panel() noexcept
    {
        if (config.rst_pin >= 0) {
            if (const auto st = lcd_rst.init(config.rst_pin, false); !HAL::is_ok(st)) {
                return from_hal_status(st);
            }
            vTaskDelay(pdMS_TO_TICKS(20));
            (void)lcd_rst.set_level(true);
            vTaskDelay(pdMS_TO_TICKS(120));
        }

        if (config.bl_pin >= 0) {
            const HAL::PwmConfig pwm_cfg{
                .pin = config.bl_pin,
                .timer = 0,
                .channel = 0,
                .freq_hz = 5000,
                .active_high = config.backlight_active_high,
                .initial_percent = 0,
            };
            if (const auto st = backlight.init(pwm_cfg); !HAL::is_ok(st)) {
                HAL::log_printf(HAL::LogLevel::Warn, TAG, "Backlight PWM init failed: %s", HAL::status_name(st));
            }
        }

        const uint16_t effective_lines =
            (config.draw_buf_lines == 0) ? height : std::min(config.draw_buf_lines, height);
        const size_t max_transfer =
            static_cast<size_t>(width) * effective_lines * sizeof(uint16_t) + 64;
        const HAL::I80BusConfig bus_cfg{
            .data_pins = config.data_pins,
            .dc_pin = config.rs_pin,
            .wr_pin = config.wr_pin,
            .cs_pin = config.cs_pin,
            .pclk_hz = config.pclk_hz,
            .max_transfer_bytes = max_transfer,
            .dma_burst_size = 64,
            .trans_queue_depth = 10,
            .swap_color_bytes = true,
            .cs_active_high = false,
            .pclk_active_neg = false,
            .pclk_idle_low = false,
        };
        if (const auto st = lcd_bus.init(bus_cfg, &Impl::on_color_trans_done, this);
            !HAL::is_ok(st)) {
            return from_hal_status(st);
        }

        for (const auto &entry : ILI9488_INIT_SEQ) {
            const auto params = std::span<const uint8_t>{entry.data.data(), entry.len};
            if (const auto st = lcd_bus.tx_param(entry.cmd, params); !HAL::is_ok(st)) {
                return from_hal_status(st);
            }
            if (entry.delay_ms > 0) {
                vTaskDelay(pdMS_TO_TICKS(entry.delay_ms));
            }
        }

        const std::array<uint8_t, 1> madctl = {madctl_for_rotation(config.rotation)};
        if (const auto st = lcd_bus.tx_param(CMD_MADCTL, madctl); !HAL::is_ok(st)) {
            return from_hal_status(st);
        }

        const uint8_t inv_cmd = config.invert_color ? CMD_INVON : CMD_INVOFF;
        if (const auto st = lcd_bus.tx_param(inv_cmd); !HAL::is_ok(st)) {
            return from_hal_status(st);
        }

        if (const auto st = lcd_bus.tx_param(CMD_SLPOUT); !HAL::is_ok(st)) {
            return from_hal_status(st);
        }
        vTaskDelay(pdMS_TO_TICKS(120));

        if (const auto st = lcd_bus.tx_param(CMD_DISPON); !HAL::is_ok(st)) {
            return from_hal_status(st);
        }
        vTaskDelay(pdMS_TO_TICKS(20));

        if (backlight.is_initialized()) {
            (void)backlight.set_duty_percent(config.initial_brightness);
        }

        HAL::log_printf(HAL::LogLevel::Info,
                        TAG,
                        "ILI9488 8-bit 8080 initialized (%ux%u, pclk=%luHz)",
                        width,
                        height,
                        static_cast<unsigned long>(config.pclk_hz));
        return Status::Ok;
    }

    void init_touch_panel() noexcept
    {
        if (!config.enable_touch) {
            return;
        }
        if (config.touch_rst_pin >= 0) {
            if (HAL::is_ok(touch_rst.init(config.touch_rst_pin, false))) {
                vTaskDelay(pdMS_TO_TICKS(10));
                (void)touch_rst.set_level(true);
                vTaskDelay(pdMS_TO_TICKS(200));
            }
        }
        if (config.touch_int_pin >= 0) {
            (void)touch_int.init(config.touch_int_pin, HAL::GpioPull::PullUp);
        }

        const HAL::I2cMasterConfig i2c_cfg{
            .port = config.touch_i2c_port,
            .sda_pin = config.touch_sda_pin,
            .scl_pin = config.touch_scl_pin,
            .device_addr = config.touch_i2c_addr,
            .clk_hz = config.touch_i2c_hz,
            .enable_internal_pullup = true,
        };
        if (const auto st = touch_i2c.init(i2c_cfg); !HAL::is_ok(st)) {
            HAL::log_printf(HAL::LogLevel::Warn, TAG, "Touch I2C init failed: %s", HAL::status_name(st));
            return;
        }

        const std::array<uint8_t, 1> reg_vendor = {FT6336U_REG_VENDOR_ID};
        const std::array<uint8_t, 1> reg_chip = {FT6336U_REG_CHIP_ID};
        std::array<uint8_t, 1> vendor_id{};
        std::array<uint8_t, 1> chip_id{};
        if (HAL::is_ok(touch_i2c.write_read(reg_vendor, vendor_id)) &&
            HAL::is_ok(touch_i2c.write_read(reg_chip, chip_id))) {
            HAL::log_printf(HAL::LogLevel::Info,
                            TAG,
                            "FT6336U detected (vendor=0x%02X, chip=0x%02X, addr=0x%02X)",
                            vendor_id[0],
                            chip_id[0],
                            config.touch_i2c_addr);
        } else {
            HAL::log_printf(HAL::LogLevel::Warn,
                            TAG,
                            "FT6336U probe NACK on addr 0x%02X (touch FPC connected?)",
                            config.touch_i2c_addr);
        }
    }

    [[nodiscard]] Status draw_bitmap(uint16_t x1,
                                     uint16_t y1,
                                     uint16_t x2,
                                     uint16_t y2,
                                     const void *color_data) noexcept
    {
        if (color_data == nullptr || x2 < x1 || y2 < y1) {
            return Status::InvalidArg;
        }

        const std::array<uint8_t, 4> caset = {
            static_cast<uint8_t>((x1 >> 8U) & 0xFFU),
            static_cast<uint8_t>(x1 & 0xFFU),
            static_cast<uint8_t>((x2 >> 8U) & 0xFFU),
            static_cast<uint8_t>(x2 & 0xFFU),
        };
        const std::array<uint8_t, 4> paset = {
            static_cast<uint8_t>((y1 >> 8U) & 0xFFU),
            static_cast<uint8_t>(y1 & 0xFFU),
            static_cast<uint8_t>((y2 >> 8U) & 0xFFU),
            static_cast<uint8_t>(y2 & 0xFFU),
        };

        if (const auto st = lcd_bus.tx_param(CMD_CASET, caset); !HAL::is_ok(st)) {
            return from_hal_status(st);
        }
        if (const auto st = lcd_bus.tx_param(CMD_PASET, paset); !HAL::is_ok(st)) {
            return from_hal_status(st);
        }

        const size_t pixels =
            static_cast<size_t>(x2 - x1 + 1U) * static_cast<size_t>(y2 - y1 + 1U);
        return from_hal_status(lcd_bus.tx_color(CMD_RAMWR, color_data, pixels * sizeof(uint16_t)));
    }

    [[nodiscard]] TouchPoint read_touch() noexcept
    {
        if (!touch_i2c.is_initialized()) {
            return {};
        }
        const std::array<uint8_t, 1> reg = {FT6336U_REG_TD_STATUS};
        std::array<uint8_t, 5> buf{};
        if (!HAL::is_ok(touch_i2c.write_read(reg, buf))) {
            return {};
        }

        const uint8_t points = static_cast<uint8_t>(buf[0] & 0x0FU);
        if (points == 0 || points > 2) {
            return {};
        }
        const uint16_t raw_x =
            static_cast<uint16_t>((static_cast<uint16_t>(buf[1] & 0x0FU) << 8U) | buf[2]);
        const uint16_t raw_y =
            static_cast<uint16_t>((static_cast<uint16_t>(buf[3] & 0x0FU) << 8U) | buf[4]);
        return map_touch_rotation(raw_x, raw_y, config.h_res, config.v_res, config.rotation);
    }

    static void on_color_trans_done(void *user_ctx)
    {
        auto *self = static_cast<Impl *>(user_ctx);
        if (self != nullptr && self->lv_disp != nullptr) {
            lv_display_flush_ready(self->lv_disp);
        }
    }

    static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
    {
        auto *self = static_cast<Impl *>(lv_display_get_user_data(disp));
        if (self == nullptr) {
            lv_display_flush_ready(disp);
            return;
        }
        const int64_t t0 = esp_timer_get_time();
        const uint32_t count = self->flush_count.fetch_add(1, std::memory_order_relaxed);
        const Status st = self->draw_bitmap(static_cast<uint16_t>(area->x1),
                                            static_cast<uint16_t>(area->y1),
                                            static_cast<uint16_t>(area->x2),
                                            static_cast<uint16_t>(area->y2),
                                            px_map);
        const int64_t dt_us = esp_timer_get_time() - t0;
        self->perf_flushes++;
        self->perf_pixels += static_cast<uint64_t>(area->x2 - area->x1 + 1) *
                             static_cast<uint64_t>(area->y2 - area->y1 + 1);
        self->perf_flush_cb_us += static_cast<uint64_t>(dt_us > 0 ? dt_us : 0);
        if (lv_display_flush_is_last(disp)) {
            self->perf_frames++;
        }
        if (count == 0) {
            HAL::log_printf(HAL::LogLevel::Info,
                            TAG,
                            "First LVGL flush (%d,%d)-(%d,%d) -> %s",
                            static_cast<int>(area->x1),
                            static_cast<int>(area->y1),
                            static_cast<int>(area->x2),
                            static_cast<int>(area->y2),
                            status_name(st));
        }
        if (!is_ok(st)) {
            lv_display_flush_ready(disp);
        }
    }

    static void lvgl_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
    {
        auto *self = static_cast<Impl *>(lv_indev_get_user_data(indev));
        if (self == nullptr) {
            data->state = LV_INDEV_STATE_RELEASED;
            return;
        }
        const int64_t t0 = esp_timer_get_time();
        const auto pt = self->read_touch();
        const int64_t dt_us = esp_timer_get_time() - t0;
        self->perf_touch_reads++;
        self->perf_touch_us += static_cast<uint64_t>(dt_us > 0 ? dt_us : 0);
        if (pt.pressed) {
            data->point.x = pt.x;
            data->point.y = pt.y;
            data->state = LV_INDEV_STATE_PRESSED;
        } else {
            data->state = LV_INDEV_STATE_RELEASED;
        }
    }

    static void lvgl_task(void *arg)
    {
        auto *self = static_cast<Impl *>(arg);
        self->perf_window_start_us = esp_timer_get_time();
        while (!self->stop_requested.load(std::memory_order_acquire)) {
            uint32_t delay_ms = LVGL_MAX_DELAY_MS;
            if (xSemaphoreTakeRecursive(self->mutex, portMAX_DELAY) == pdTRUE) {
                const uint32_t flushes_before = self->perf_flushes;
                const int64_t t0 = esp_timer_get_time();
                delay_ms = lv_timer_handler();
                const int64_t dt_us = esp_timer_get_time() - t0;
                if (self->perf_flushes > flushes_before && dt_us > 0) {
                    const auto u = static_cast<uint32_t>(dt_us);
                    self->perf_handler_us += u;
                    if (u > self->perf_handler_max_us) {
                        self->perf_handler_max_us = u;
                    }
                }
                const int64_t now_us = esp_timer_get_time();
                if (now_us - self->perf_window_start_us >= 2'000'000) {
                    if (self->perf_frames > 0) {
                        const uint32_t elapsed_ms =
                            static_cast<uint32_t>((now_us - self->perf_window_start_us) / 1000);
                        const uint32_t fps_x10 =
                            elapsed_ms > 0 ? (self->perf_frames * 10000U) / elapsed_ms : 0U;
                        const uint32_t avg_frame_ms =
                            static_cast<uint32_t>(self->perf_handler_us / self->perf_frames / 1000U);
                        const uint32_t max_frame_ms = self->perf_handler_max_us / 1000U;
                        const uint32_t avg_flush_us =
                            self->perf_flushes > 0
                                ? static_cast<uint32_t>(self->perf_flush_cb_us / self->perf_flushes)
                                : 0U;
                        const uint32_t avg_touch_us =
                            self->perf_touch_reads > 0
                                ? static_cast<uint32_t>(self->perf_touch_us / self->perf_touch_reads)
                                : 0U;
                        HAL::log_printf(
                            HAL::LogLevel::Info,
                            TAG,
                            "Perf: %u.%u FPS | frames=%u flushes=%u px/f=%u | frame_avg=%ums max=%ums | flush_cb=%uus touch=%uus | free_int=%u",
                            static_cast<unsigned>(fps_x10 / 10U),
                            static_cast<unsigned>(fps_x10 % 10U),
                            static_cast<unsigned>(self->perf_frames),
                            static_cast<unsigned>(self->perf_flushes),
                            static_cast<unsigned>(self->perf_pixels / self->perf_frames),
                            static_cast<unsigned>(avg_frame_ms),
                            static_cast<unsigned>(max_frame_ms),
                            static_cast<unsigned>(avg_flush_us),
                            static_cast<unsigned>(avg_touch_us),
                            static_cast<unsigned>(
                                heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
                    }
                    self->perf_window_start_us = now_us;
                    self->perf_frames = 0;
                    self->perf_flushes = 0;
                    self->perf_pixels = 0;
                    self->perf_flush_cb_us = 0;
                    self->perf_handler_us = 0;
                    self->perf_handler_max_us = 0;
                    self->perf_touch_reads = 0;
                    self->perf_touch_us = 0;
                }
                xSemaphoreGiveRecursive(self->mutex);
            }
            delay_ms = std::clamp(delay_ms, LVGL_MIN_DELAY_MS, LVGL_MAX_DELAY_MS);
            vTaskDelay(pdMS_TO_TICKS(delay_ms));
        }
        self->task_handle = nullptr;
        vTaskDelete(nullptr);
    }
};

DisplayLockGuard::DisplayLockGuard(Display &display, uint32_t timeout_ms) noexcept
    : display_(display), locked_(display.lock(timeout_ms))
{
}

DisplayLockGuard::~DisplayLockGuard()
{
    if (locked_) {
        display_.unlock();
    }
}

Display::Display()
    : impl_(std::make_unique<Impl>())
{
}

Display::~Display()
{
    deinit();
}

Display::Display(Display &&other) noexcept = default;
Display &Display::operator=(Display &&other) noexcept = default;

Status Display::init(const DisplayConfig &config)
{
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    deinit();

    impl_->config = config;
    const bool swapped = (config.rotation == DisplayRotation::Deg90 ||
                          config.rotation == DisplayRotation::Deg270);
    impl_->width = swapped ? config.v_res : config.h_res;
    impl_->height = swapped ? config.h_res : config.v_res;

    impl_->mutex = xSemaphoreCreateRecursiveMutex();
    if (impl_->mutex == nullptr) {
        return Status::NoMem;
    }

    if (const Status st = impl_->init_lcd_panel(); !is_ok(st)) {
        deinit();
        return st;
    }

    impl_->init_touch_panel();

    if (!lv_is_initialized()) {
        lv_init();
    }
    lv_tick_set_cb(&lvgl_tick_ms);

    const uint16_t effective_lines =
        (config.draw_buf_lines == 0) ? impl_->height : std::min(config.draw_buf_lines, impl_->height);
    const size_t buf_bytes =
        static_cast<size_t>(impl_->width) * effective_lines * sizeof(uint16_t);
    impl_->draw_buf_1.reset(impl_->lcd_bus.alloc_draw_buffer(buf_bytes, config.draw_buf_in_psram));
    if (!impl_->draw_buf_1) {
        HAL::log_printf(HAL::LogLevel::Error, TAG, "Failed to alloc draw buffer 1 (%zu bytes)", buf_bytes);
        deinit();
        return Status::NoMem;
    }

    if (config.double_buffer) {
        impl_->draw_buf_2.reset(
            impl_->lcd_bus.alloc_draw_buffer(buf_bytes, config.draw_buf_in_psram));
        if (!impl_->draw_buf_2) {
            HAL::log_printf(HAL::LogLevel::Warn, TAG, "Draw buffer 2 alloc failed, using single buffer");
        }
    }

    impl_->lv_disp = lv_display_create(impl_->width, impl_->height);
    if (impl_->lv_disp == nullptr) {
        deinit();
        return Status::NoMem;
    }
    lv_display_set_color_format(impl_->lv_disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_user_data(impl_->lv_disp, impl_.get());
    lv_display_set_flush_cb(impl_->lv_disp, &Impl::lvgl_flush_cb);
    lv_display_set_buffers(impl_->lv_disp,
                           impl_->draw_buf_1.get(),
                           impl_->draw_buf_2.get(),
                           buf_bytes,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    if (lv_timer_t *refr_timer = lv_display_get_refr_timer(impl_->lv_disp);
        refr_timer != nullptr) {
        lv_timer_set_period(refr_timer, LVGL_REFR_PERIOD_MS);
    }

    if (impl_->touch_i2c.is_initialized()) {
        impl_->lv_touch = lv_indev_create();
        if (impl_->lv_touch != nullptr) {
            lv_indev_set_type(impl_->lv_touch, LV_INDEV_TYPE_POINTER);
            lv_indev_set_display(impl_->lv_touch, impl_->lv_disp);
            lv_indev_set_user_data(impl_->lv_touch, impl_.get());
            lv_indev_set_read_cb(impl_->lv_touch, &Impl::lvgl_touch_read_cb);
            if (lv_timer_t *indev_timer = lv_indev_get_read_timer(impl_->lv_touch);
                indev_timer != nullptr) {
                lv_timer_set_period(indev_timer, LVGL_INDEV_PERIOD_MS);
            }
        }
    }

    impl_->stop_requested.store(false, std::memory_order_release);
    const BaseType_t created = xTaskCreatePinnedToCore(
        &Impl::lvgl_task,
        "lvgl_task",
        config.task_stack_bytes,
        impl_.get(),
        config.task_priority,
        &impl_->task_handle,
        config.task_core);
    if (created != pdPASS) {
        HAL::log_printf(HAL::LogLevel::Error, TAG, "Failed to create LVGL task");
        deinit();
        return Status::NoMem;
    }

    impl_->initialized = true;
    HAL::log_printf(
        HAL::LogLevel::Info,
        TAG,
        "LVGL %d.%d.%d started (%ux%u, %s-buffer, %zu bytes/buf, touch=%s, "
        "free_internal=%u, free_psram=%u)",
        LVGL_VERSION_MAJOR,
        LVGL_VERSION_MINOR,
        LVGL_VERSION_PATCH,
        impl_->width,
        impl_->height,
        impl_->draw_buf_2 ? "double" : "single",
        buf_bytes,
        impl_->lv_touch != nullptr ? "on" : "off",
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
    return Status::Ok;
}

void Display::deinit() noexcept
{
    if (!impl_) {
        return;
    }

    if (impl_->task_handle != nullptr) {
        impl_->stop_requested.store(true, std::memory_order_release);
        for (int i = 0; i < 100 && impl_->task_handle != nullptr; ++i) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    if (impl_->lv_touch != nullptr) {
        lv_indev_delete(impl_->lv_touch);
        impl_->lv_touch = nullptr;
    }
    if (impl_->lv_disp != nullptr) {
        lv_display_delete(impl_->lv_disp);
        impl_->lv_disp = nullptr;
    }

    impl_->draw_buf_2.reset();
    impl_->draw_buf_1.reset();
    impl_->touch_i2c.deinit();
    impl_->touch_int.deinit();
    impl_->touch_rst.deinit();
    impl_->backlight.deinit();
    impl_->lcd_bus.deinit();
    impl_->lcd_rst.deinit();

    if (impl_->mutex != nullptr) {
        vSemaphoreDelete(impl_->mutex);
        impl_->mutex = nullptr;
    }
    impl_->initialized = false;
}

bool Display::is_initialized() const noexcept
{
    return impl_ && impl_->initialized;
}

bool Display::lock(uint32_t timeout_ms) noexcept
{
    if (!impl_ || impl_->mutex == nullptr) {
        return false;
    }
    const TickType_t ticks =
        (timeout_ms == UINT32_MAX) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTakeRecursive(impl_->mutex, ticks) == pdTRUE;
}

void Display::unlock() noexcept
{
    if (impl_ && impl_->mutex != nullptr) {
        xSemaphoreGiveRecursive(impl_->mutex);
    }
}

Status Display::set_brightness(uint8_t percent) noexcept
{
    if (!impl_ || !impl_->initialized) {
        return Status::InvalidState;
    }
    return from_hal_status(impl_->backlight.set_duty_percent(percent));
}

lv_display_t *Display::lv_display() const noexcept
{
    return impl_ ? impl_->lv_disp : nullptr;
}

lv_indev_t *Display::lv_touch_indev() const noexcept
{
    return impl_ ? impl_->lv_touch : nullptr;
}

void Display::show_demo_screen()
{
    DisplayLockGuard guard(*this);
    if (!guard) {
        return;
    }

    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B1220), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    constexpr std::array<uint32_t, 3> BAR_COLORS = {0xFF0000, 0x00FF00, 0x0000FF};
    const int32_t bar_w = lv_display_get_horizontal_resolution(impl_->lv_disp) / 3;
    for (size_t i = 0; i < BAR_COLORS.size(); ++i) {
        lv_obj_t *bar = lv_obj_create(scr);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, bar_w + 1, 20);
        lv_obj_set_pos(bar, static_cast<int32_t>(i) * bar_w, 0);
        lv_obj_set_style_bg_color(bar, lv_color_hex(BAR_COLORS[i]), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    }

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text_fmt(
        title, "Milo + LVGL %d.%d.%d", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH);
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 36);

    lv_obj_t *subtitle = lv_label_create(scr);
    lv_label_set_text(subtitle, "ILI9488 8-bit 8080 | FT6336U");
    lv_obj_set_style_text_color(subtitle, lv_color_hex(0x38BDF8), LV_PART_MAIN);
    lv_obj_align(subtitle, LV_ALIGN_TOP_MID, 0, 62);

    lv_obj_t *arc = lv_arc_create(scr);
    lv_obj_set_size(arc, 140, 140);
    lv_arc_set_rotation(arc, 270);
    lv_arc_set_bg_angles(arc, 0, 360);
    lv_obj_remove_style(arc, nullptr, LV_PART_KNOB);
    lv_obj_set_clickable(arc, false);
    lv_obj_align(arc, LV_ALIGN_TOP_MID, 0, 100);

    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, arc);
    lv_anim_set_exec_cb(&anim, [](void *obj, int32_t v) {
        lv_arc_set_value(static_cast<lv_obj_t *>(obj), v);
    });
    lv_anim_set_duration(&anim, 1800);
    lv_anim_set_repeat_count(&anim, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_repeat_delay(&anim, 200);
    lv_anim_set_values(&anim, 0, 100);
    lv_anim_start(&anim);

    lv_obj_t *btn = lv_button_create(scr);
    lv_obj_set_size(btn, 220, 56);
    lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, 265);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x2563EB), LV_PART_MAIN);

    lv_obj_t *btn_label = lv_label_create(btn);
    lv_label_set_text(btn_label, "Touch Test: 0");
    lv_obj_center(btn_label);

    lv_obj_add_event_cb(
        btn,
        [](lv_event_t *e) {
            static uint32_t s_clicks = 0;
            ++s_clicks;
            auto *lbl = static_cast<lv_obj_t *>(lv_event_get_user_data(e));
            lv_label_set_text_fmt(lbl, "Touch Test: %lu", static_cast<unsigned long>(s_clicks));
        },
        LV_EVENT_CLICKED,
        btn_label);

    lv_obj_t *bl_label = lv_label_create(scr);
    lv_label_set_text_fmt(bl_label, "Backlight: %u%%", impl_->config.initial_brightness);
    lv_obj_set_style_text_color(bl_label, lv_color_hex(0xE2E8F0), LV_PART_MAIN);
    lv_obj_align(bl_label, LV_ALIGN_TOP_MID, 0, 345);

    lv_obj_t *slider = lv_slider_create(scr);
    lv_obj_set_width(slider, 240);
    lv_slider_set_range(slider, 10, 100);
    lv_slider_set_value(slider, impl_->config.initial_brightness, LV_ANIM_OFF);
    lv_obj_align(slider, LV_ALIGN_TOP_MID, 0, 378);

    lv_obj_set_user_data(slider, bl_label);
    lv_obj_add_event_cb(
        slider,
        [](lv_event_t *e) {
            auto *disp = static_cast<Display *>(lv_event_get_user_data(e));
            auto *sld = static_cast<lv_obj_t *>(lv_event_get_target(e));
            auto *lbl = static_cast<lv_obj_t *>(lv_obj_get_user_data(sld));
            const auto val = static_cast<uint8_t>(lv_slider_get_value(sld));
            (void)disp->set_brightness(val);
            if (lbl != nullptr) {
                lv_label_set_text_fmt(lbl, "Backlight: %u%%", val);
            }
        },
        LV_EVENT_VALUE_CHANGED,
        this);
}

} // namespace BSP
