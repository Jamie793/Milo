#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_err.h"

namespace MAX98357A {

inline constexpr uint32_t DEFAULT_SAMPLE_RATE = 16000;
inline constexpr uint32_t DEFAULT_DMA_DESC_NUM = 8;
inline constexpr uint32_t DEFAULT_DMA_FRAME_NUM = 480;
inline constexpr uint32_t DEFAULT_WRITE_TIMEOUT_MS = 1000;
inline constexpr uint8_t DEFAULT_VOLUME = 70;
inline constexpr uint8_t MAX_VOLUME = 100;

/**
 * @brief Hardware and I2S configuration for MAX98357A Class-D amplifier.
 */
struct Config {
    int i2s_port = I2S_NUM_1;
    gpio_num_t bclk_gpio = GPIO_NUM_15;   /**< Bit clock (BCLK) */
    gpio_num_t ws_gpio = GPIO_NUM_16;     /**< Word select / Left-Right clock (LRC / LRCLK) */
    gpio_num_t dout_gpio = GPIO_NUM_17;   /**< Serial audio data out -> MAX98357A DIN */
    gpio_num_t sd_gpio = GPIO_NUM_NC;     /**< Optional shutdown pin (SD); GPIO_NUM_NC if unused */

    uint32_t sample_rate = DEFAULT_SAMPLE_RATE;
    i2s_slot_mode_t slot_mode = I2S_SLOT_MODE_MONO;
    uint32_t dma_desc_num = DEFAULT_DMA_DESC_NUM;
    uint32_t dma_frame_num = DEFAULT_DMA_FRAME_NUM;
    uint8_t volume = DEFAULT_VOLUME;      /**< Software volume [0..100] */
};

/**
 * @brief RAII driver for the MAX98357A I2S Class-D audio amplifier.
 *
 * Manages an ESP-IDF standard I2S TX channel and optional hardware shutdown (SD) pin.
 * Supports 16-bit signed linear PCM playback with software volume control, mute,
 * runtime sample rate switching, and built-in sine tone generation for hardware testing.
 */
class Speaker {
public:
    Speaker() = default;
    ~Speaker();

    Speaker(const Speaker &) = delete;
    Speaker &operator=(const Speaker &) = delete;
    Speaker(Speaker &&other) noexcept;
    Speaker &operator=(Speaker &&other) noexcept;

    /**
     * @brief Initialize the I2S TX channel and optional SD GPIO.
     */
    [[nodiscard]] esp_err_t init(const Config &config);

    /**
     * @brief Disable and release the I2S TX channel and shutdown amplifier if SD GPIO is configured.
     */
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept { return tx_handle_ != nullptr; }
    [[nodiscard]] uint32_t sample_rate() const noexcept { return config_.sample_rate; }
    [[nodiscard]] i2s_slot_mode_t slot_mode() const noexcept { return config_.slot_mode; }

    /**
     * @brief Reconfigure sample rate and slot mode at runtime.
     */
    [[nodiscard]] esp_err_t set_sample_rate(uint32_t sample_rate, i2s_slot_mode_t slot_mode);

    /**
     * @brief Set software output volume in range [0..100].
     */
    void set_volume(uint8_t volume) noexcept;
    [[nodiscard]] uint8_t volume() const noexcept { return volume_; }

    /**
     * @brief Mute or unmute output (also drives SD GPIO low when configured).
     */
    [[nodiscard]] esp_err_t set_mute(bool mute);
    [[nodiscard]] bool is_muted() const noexcept { return muted_; }

    /**
     * @brief Write 16-bit signed PCM samples to the amplifier.
     *
     * @param samples       Interleaved 16-bit PCM samples (mono or stereo according to slot_mode).
     * @param bytes_written Optional total bytes written to I2S DMA.
     * @param timeout_ms    Timeout per I2S DMA chunk write in milliseconds.
     */
    [[nodiscard]] esp_err_t write_pcm(std::span<const int16_t> samples,
                                      size_t *bytes_written = nullptr,
                                      uint32_t timeout_ms = DEFAULT_WRITE_TIMEOUT_MS);

    /**
     * @brief Output zero-filled silence frames to flush residual audio cleanly.
     */
    [[nodiscard]] esp_err_t play_silence(uint32_t duration_ms,
                                         uint32_t timeout_ms = DEFAULT_WRITE_TIMEOUT_MS);

    /**
     * @brief Generate and play a sine wave tone with short fade-in/out ramps.
     */
    [[nodiscard]] esp_err_t play_tone(uint32_t frequency_hz,
                                      uint32_t duration_ms,
                                      uint32_t timeout_ms = DEFAULT_WRITE_TIMEOUT_MS);

private:
    [[nodiscard]] esp_err_t set_sd_level(bool enabled) noexcept;

    Config config_{};
    i2s_chan_handle_t tx_handle_ = nullptr;
    bool enabled_ = false;
    bool sd_configured_ = false;
    bool muted_ = false;
    uint8_t volume_ = DEFAULT_VOLUME;
};

} // namespace MAX98357A
