#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_err.h"

namespace INMP441 {

inline constexpr uint32_t DEFAULT_SAMPLE_RATE = 16000;
inline constexpr uint32_t DEFAULT_DMA_DESC_NUM = 8;
inline constexpr uint32_t DEFAULT_DMA_FRAME_NUM = 480;
inline constexpr uint32_t DEFAULT_READ_TIMEOUT_MS = 1000;
inline constexpr uint32_t DEFAULT_WARMUP_MS = 100;
inline constexpr uint8_t DEFAULT_BIT_SHIFT = 14;
inline constexpr uint8_t MAX_BIT_SHIFT = 24;

/**
 * @brief Channel selection mode for INMP441 L/R pin configuration.
 */
enum class ChannelMode {
    Auto = 0, /**< Read both stereo slots and pick the non-zero channel (works with L/R tied to GND or 3.3V) */
    Left,     /**< Read left slot only (L/R pin tied to GND) */
    Right,    /**< Read right slot only (L/R pin tied to 3.3V) */
};

/**
 * @brief Hardware and I2S configuration for the INMP441 MEMS microphone.
 */
struct Config {
    int i2s_port = I2S_NUM_0;
    gpio_num_t bclk_gpio = GPIO_NUM_4;    /**< Serial clock (SCK / BCLK) */
    gpio_num_t ws_gpio = GPIO_NUM_5;      /**< Word select (WS / LRCLK) */
    gpio_num_t din_gpio = GPIO_NUM_6;     /**< Serial data out from INMP441 (SD) -> ESP32 DIN */

    uint32_t sample_rate = DEFAULT_SAMPLE_RATE;
    ChannelMode channel_mode = ChannelMode::Auto;
    uint32_t dma_desc_num = DEFAULT_DMA_DESC_NUM;
    uint32_t dma_frame_num = DEFAULT_DMA_FRAME_NUM;
    uint32_t warmup_ms = DEFAULT_WARMUP_MS; /**< Initial power-up transient to discard in init() */
    uint8_t bit_shift = DEFAULT_BIT_SHIFT;  /**< Right-shift applied to 32-bit I2S slot data to form int16_t PCM */
};

/**
 * @brief Optional capture diagnostics collected during read_pcm() or record_pcm().
 */
struct CaptureStats {
    size_t samples = 0;
    size_t left_non_zero = 0;
    size_t right_non_zero = 0;
    int32_t raw_min = 0;
    int32_t raw_max = 0;
    int16_t pcm_peak = 0;
    uint32_t pcm_avg_abs = 0;
};

/**
 * @brief RAII driver for the INMP441 I2S digital MEMS microphone.
 *
 * Manages an ESP-IDF standard I2S RX channel configured for 32-bit Philips I2S slots,
 * converts INMP441 24-bit left-aligned samples into 16-bit signed linear mono PCM,
 * and supports runtime sample rate switching and fixed-duration recording.
 */
class Microphone {
public:
    Microphone() = default;
    ~Microphone();

    Microphone(const Microphone &) = delete;
    Microphone &operator=(const Microphone &) = delete;
    Microphone(Microphone &&other) noexcept;
    Microphone &operator=(Microphone &&other) noexcept;

    /**
     * @brief Initialize the I2S RX channel and discard optional power-up warmup samples.
     */
    [[nodiscard]] esp_err_t init(const Config &config);

    /**
     * @brief Disable and release the I2S RX channel.
     */
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept { return rx_handle_ != nullptr; }
    [[nodiscard]] uint32_t sample_rate() const noexcept { return config_.sample_rate; }
    [[nodiscard]] ChannelMode channel_mode() const noexcept { return config_.channel_mode; }

    /**
     * @brief Reconfigure sample rate at runtime.
     */
    [[nodiscard]] esp_err_t set_sample_rate(uint32_t sample_rate);

    /**
     * @brief Set right-shift amount [0..MAX_BIT_SHIFT] used when converting 32-bit I2S samples to int16_t.
     */
    void set_bit_shift(uint8_t bit_shift) noexcept;
    [[nodiscard]] uint8_t bit_shift() const noexcept { return bit_shift_; }

    /**
     * @brief Read and discard audio for the specified duration (e.g. to flush transients).
     */
    [[nodiscard]] esp_err_t discard(uint32_t duration_ms,
                                    uint32_t timeout_ms = DEFAULT_READ_TIMEOUT_MS);

    /**
     * @brief Read 16-bit signed mono PCM samples from the microphone.
     *
     * Blocks until out_samples is filled or an I2S error/timeout occurs.
     *
     * @param out_samples  Destination buffer for 16-bit mono PCM samples.
     * @param samples_read Optional actual number of samples written to out_samples.
     * @param timeout_ms   Timeout per I2S DMA chunk read in milliseconds.
     * @param stats        Optional capture statistics for this read call.
     */
    [[nodiscard]] esp_err_t read_pcm(std::span<int16_t> out_samples,
                                     size_t *samples_read = nullptr,
                                     uint32_t timeout_ms = DEFAULT_READ_TIMEOUT_MS,
                                     CaptureStats *stats = nullptr);

    /**
     * @brief Record a fixed duration of 16-bit signed mono PCM into out_pcm.
     */
    [[nodiscard]] esp_err_t record_pcm(uint32_t duration_ms,
                                       std::vector<int16_t> &out_pcm,
                                       CaptureStats *stats = nullptr,
                                       uint32_t timeout_ms = DEFAULT_READ_TIMEOUT_MS);

private:
    Config config_{};
    i2s_chan_handle_t rx_handle_ = nullptr;
    bool enabled_ = false;
    uint8_t bit_shift_ = DEFAULT_BIT_SHIFT;
};

} // namespace INMP441
