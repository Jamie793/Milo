#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "bsp_pins.hpp"
#include "bsp_types.hpp"

namespace BSP {

inline constexpr uint32_t MIC_DEFAULT_SAMPLE_RATE = 16000;
inline constexpr uint32_t MIC_DEFAULT_DMA_DESC_NUM = 8;
inline constexpr uint32_t MIC_DEFAULT_DMA_FRAME_NUM = 480;
inline constexpr uint32_t MIC_DEFAULT_READ_TIMEOUT_MS = 1000;
inline constexpr uint32_t MIC_DEFAULT_WARMUP_MS = 100;
inline constexpr uint8_t MIC_DEFAULT_BIT_SHIFT = 14;
inline constexpr uint8_t MIC_MAX_BIT_SHIFT = 24;

/**
 * @brief Channel selection mode for onboard INMP441 L/R pin configuration.
 */
enum class MicChannelMode {
    Auto = 0, /**< Read both stereo slots and pick the non-zero channel */
    Left,     /**< Read left slot only (L/R tied to GND) */
    Right,    /**< Read right slot only (L/R tied to 3.3V) */
};

/**
 * @brief Board-level configuration for the onboard microphone (INMP441).
 */
struct MicConfig {
    int i2s_port = Pins::MIC_I2S_PORT;
    PinId bclk_pin = Pins::MIC_BCLK;
    PinId ws_pin = Pins::MIC_WS;
    PinId din_pin = Pins::MIC_DIN;

    uint32_t sample_rate = MIC_DEFAULT_SAMPLE_RATE;
    MicChannelMode channel_mode = MicChannelMode::Auto;
    uint32_t dma_desc_num = MIC_DEFAULT_DMA_DESC_NUM;
    uint32_t dma_frame_num = MIC_DEFAULT_DMA_FRAME_NUM;
    uint32_t warmup_ms = MIC_DEFAULT_WARMUP_MS;
    uint8_t bit_shift = MIC_DEFAULT_BIT_SHIFT;
};

/**
 * @brief Optional capture diagnostics collected during read_pcm() or record_pcm().
 */
struct MicCaptureStats {
    size_t samples = 0;
    size_t left_non_zero = 0;
    size_t right_non_zero = 0;
    int32_t raw_min = 0;
    int32_t raw_max = 0;
    int16_t pcm_peak = 0;
    uint32_t pcm_avg_abs = 0;
};

/**
 * @brief Platform-agnostic board-level microphone driver (INMP441 over HAL::I2sRxChannel).
 */
class Microphone {
public:
    Microphone();
    ~Microphone();

    Microphone(const Microphone &) = delete;
    Microphone &operator=(const Microphone &) = delete;
    Microphone(Microphone &&other) noexcept;
    Microphone &operator=(Microphone &&other) noexcept;

    [[nodiscard]] Status init(const MicConfig &config = MicConfig{});
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept;
    [[nodiscard]] uint32_t sample_rate() const noexcept;
    [[nodiscard]] MicChannelMode channel_mode() const noexcept;

    [[nodiscard]] Status set_sample_rate(uint32_t sample_rate);

    void set_bit_shift(uint8_t bit_shift) noexcept;
    [[nodiscard]] uint8_t bit_shift() const noexcept;

    [[nodiscard]] Status discard(uint32_t duration_ms,
                                 uint32_t timeout_ms = MIC_DEFAULT_READ_TIMEOUT_MS);

    [[nodiscard]] Status read_pcm(std::span<int16_t> out_samples,
                                  size_t *samples_read = nullptr,
                                  uint32_t timeout_ms = MIC_DEFAULT_READ_TIMEOUT_MS,
                                  MicCaptureStats *stats = nullptr);

    [[nodiscard]] Status record_pcm(uint32_t duration_ms,
                                    std::vector<int16_t> &out_pcm,
                                    MicCaptureStats *stats = nullptr,
                                    uint32_t timeout_ms = MIC_DEFAULT_READ_TIMEOUT_MS);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace BSP
