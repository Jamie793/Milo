#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#include "hal_types.hpp"

namespace HAL {

enum class I2sDataWidth {
    Bits16,
    Bits32,
};

enum class I2sSlotMode {
    MonoLeft,
    MonoRight,
    StereoBoth,
};

struct I2sRxConfig {
    int port = 0;
    PinId bclk_pin = PIN_NONE;
    PinId ws_pin = PIN_NONE;
    PinId din_pin = PIN_NONE;

    uint32_t sample_rate = 16000;
    I2sDataWidth data_width = I2sDataWidth::Bits32;
    I2sSlotMode slot_mode = I2sSlotMode::StereoBoth;
    uint32_t dma_desc_num = 8;
    uint32_t dma_frame_num = 480;
};

struct I2sTxConfig {
    int port = 1;
    PinId bclk_pin = PIN_NONE;
    PinId ws_pin = PIN_NONE;
    PinId dout_pin = PIN_NONE;

    uint32_t sample_rate = 16000;
    I2sDataWidth data_width = I2sDataWidth::Bits16;
    I2sSlotMode slot_mode = I2sSlotMode::MonoLeft;
    uint32_t dma_desc_num = 8;
    uint32_t dma_frame_num = 480;
};

/**
 * @brief Platform-agnostic RAII interface for a standard-mode I2S RX channel.
 */
class I2sRxChannel {
public:
    I2sRxChannel();
    ~I2sRxChannel();

    I2sRxChannel(const I2sRxChannel &) = delete;
    I2sRxChannel &operator=(const I2sRxChannel &) = delete;
    I2sRxChannel(I2sRxChannel &&other) noexcept;
    I2sRxChannel &operator=(I2sRxChannel &&other) noexcept;

    [[nodiscard]] Status init(const I2sRxConfig &config);
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept;
    [[nodiscard]] uint32_t sample_rate() const noexcept;

    [[nodiscard]] Status reconfig_clock(uint32_t sample_rate);
    [[nodiscard]] Status read(std::span<uint8_t> out_buf,
                              size_t *bytes_read,
                              uint32_t timeout_ms);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Platform-agnostic RAII interface for a standard-mode I2S TX channel.
 */
class I2sTxChannel {
public:
    I2sTxChannel();
    ~I2sTxChannel();

    I2sTxChannel(const I2sTxChannel &) = delete;
    I2sTxChannel &operator=(const I2sTxChannel &) = delete;
    I2sTxChannel(I2sTxChannel &&other) noexcept;
    I2sTxChannel &operator=(I2sTxChannel &&other) noexcept;

    [[nodiscard]] Status init(const I2sTxConfig &config);
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept;
    [[nodiscard]] uint32_t sample_rate() const noexcept;
    [[nodiscard]] I2sSlotMode slot_mode() const noexcept;

    [[nodiscard]] Status reconfig(uint32_t sample_rate, I2sSlotMode slot_mode);
    [[nodiscard]] Status write(std::span<const uint8_t> data,
                               size_t *bytes_written,
                               uint32_t timeout_ms);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace HAL
