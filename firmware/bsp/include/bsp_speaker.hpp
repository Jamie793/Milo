#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#include "bsp_pins.hpp"
#include "bsp_types.hpp"

namespace BSP {

inline constexpr uint32_t SPEAKER_DEFAULT_SAMPLE_RATE = 16000;
inline constexpr uint32_t SPEAKER_DEFAULT_DMA_DESC_NUM = 8;
inline constexpr uint32_t SPEAKER_DEFAULT_DMA_FRAME_NUM = 480;
inline constexpr uint32_t SPEAKER_DEFAULT_WRITE_TIMEOUT_MS = 1000;
inline constexpr uint8_t SPEAKER_DEFAULT_VOLUME = 70;
inline constexpr uint8_t SPEAKER_MAX_VOLUME = 100;
inline constexpr float SPEAKER_DEFAULT_GAIN = 1.0f;
inline constexpr float SPEAKER_MAX_GAIN = 4.0f;

enum class AudioChannels : uint8_t {
    Mono = 1,
    Stereo = 2,
};

/**
 * @brief Board-level configuration for the onboard speaker amplifier (MAX98357A).
 */
struct SpeakerConfig {
    int i2s_port = Pins::SPEAKER_I2S_PORT;
    PinId bclk_pin = Pins::SPEAKER_BCLK;
    PinId ws_pin = Pins::SPEAKER_WS;
    PinId dout_pin = Pins::SPEAKER_DOUT;
    PinId sd_pin = Pins::SPEAKER_SD;

    uint32_t sample_rate = SPEAKER_DEFAULT_SAMPLE_RATE;
    AudioChannels channels = AudioChannels::Mono;
    uint32_t dma_desc_num = SPEAKER_DEFAULT_DMA_DESC_NUM;
    uint32_t dma_frame_num = SPEAKER_DEFAULT_DMA_FRAME_NUM;
    uint8_t volume = SPEAKER_DEFAULT_VOLUME; /**< Software volume [0..100] */
    float software_gain = SPEAKER_DEFAULT_GAIN; /**< Linear digital gain boost [0.1..4.0] */
};

/**
 * @brief Platform-agnostic board-level speaker driver (MAX98357A over HAL).
 */
class Speaker {
public:
    Speaker();
    ~Speaker();

    Speaker(const Speaker &) = delete;
    Speaker &operator=(const Speaker &) = delete;
    Speaker(Speaker &&other) noexcept;
    Speaker &operator=(Speaker &&other) noexcept;

    [[nodiscard]] Status init(const SpeakerConfig &config = SpeakerConfig{});
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept;
    [[nodiscard]] uint32_t sample_rate() const noexcept;
    [[nodiscard]] AudioChannels channels() const noexcept;

    [[nodiscard]] Status set_sample_rate(uint32_t sample_rate, AudioChannels channels);

    void set_volume(uint8_t volume) noexcept;
    [[nodiscard]] uint8_t volume() const noexcept;

    [[nodiscard]] Status set_mute(bool mute);
    [[nodiscard]] bool is_muted() const noexcept;

    [[nodiscard]] Status write_pcm(std::span<const int16_t> samples,
                                   size_t *bytes_written = nullptr,
                                   uint32_t timeout_ms = SPEAKER_DEFAULT_WRITE_TIMEOUT_MS);

    [[nodiscard]] Status play_silence(uint32_t duration_ms,
                                      uint32_t timeout_ms = SPEAKER_DEFAULT_WRITE_TIMEOUT_MS);

    [[nodiscard]] Status play_tone(uint32_t frequency_hz,
                                   uint32_t duration_ms,
                                   uint32_t timeout_ms = SPEAKER_DEFAULT_WRITE_TIMEOUT_MS);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace BSP
