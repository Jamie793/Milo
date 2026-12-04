#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#include "hal_types.hpp"

namespace HAL {

struct I80BusConfig {
    std::array<PinId, 8> data_pins = {
        PIN_NONE, PIN_NONE, PIN_NONE, PIN_NONE, PIN_NONE, PIN_NONE, PIN_NONE, PIN_NONE};
    PinId dc_pin = PIN_NONE;
    PinId wr_pin = PIN_NONE;
    PinId cs_pin = PIN_NONE;

    uint32_t pclk_hz = 8'000'000;
    size_t max_transfer_bytes = 320 * 40 * 2 + 64;
    size_t dma_burst_size = 64;
    size_t trans_queue_depth = 10;
    bool swap_color_bytes = true;
    bool cs_active_high = false;
    bool pclk_active_neg = false;
    bool pclk_idle_low = false;
};

/**
 * @brief Platform-agnostic RAII interface for an 8-bit Intel 8080 parallel LCD bus with GDMA.
 */
class I80Bus {
public:
    using TransferDoneCallback = void (*)(void *user_ctx);

    I80Bus();
    ~I80Bus();

    I80Bus(const I80Bus &) = delete;
    I80Bus &operator=(const I80Bus &) = delete;
    I80Bus(I80Bus &&other) noexcept;
    I80Bus &operator=(I80Bus &&other) noexcept;

    [[nodiscard]] Status init(const I80BusConfig &config,
                              TransferDoneCallback on_color_done = nullptr,
                              void *user_ctx = nullptr);
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept;

    [[nodiscard]] void *alloc_draw_buffer(size_t bytes, bool in_psram) const noexcept;
    static void free_draw_buffer(void *ptr) noexcept;

    [[nodiscard]] Status tx_param(uint8_t cmd, std::span<const uint8_t> params = {}) noexcept;
    [[nodiscard]] Status tx_color(uint8_t cmd, const void *color_data, size_t bytes) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace HAL
