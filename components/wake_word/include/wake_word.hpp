#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "esp_err.h"

namespace WakeWord {

inline constexpr uint32_t SAMPLE_RATE = 16000;
inline constexpr float DEFAULT_DET_THRESHOLD = 0.50f;
inline constexpr int DEFAULT_VAD_MIN_SPEECH_MS = 160;
inline constexpr int DEFAULT_VAD_MIN_NOISE_MS = 650;
inline constexpr int DEFAULT_VAD_DELAY_MS = 128;
inline constexpr int DEFAULT_MN_DURATION_MS = 6000;

/**
 * @brief Custom Chinese wake phrase entry (space-separated lowercase pinyin without tones).
 */
struct Phrase {
    int id = 1;
    std::string pinyin; /**< e.g. "ni hao mi nuo", "mi nuo mi nuo", "xiao mi nuo" */
};

/**
 * @brief Configuration for the ESP-SR AFE + MultiNet7 wake-word & neural VAD engine.
 */
struct Config {
    std::string model_partition = "model";
    std::vector<Phrase> wake_phrases = {
        {1, "ni hao mi nuo"},
        {2, "mi nuo mi nuo"},
        {3, "xiao mi nuo"},
        {4, "mi nuo"},
    };
    float det_threshold = DEFAULT_DET_THRESHOLD; /**< MultiNet7 trigger threshold [0.0 .. 0.9999] */
    int vad_min_speech_ms = DEFAULT_VAD_MIN_SPEECH_MS;
    int vad_min_noise_ms = DEFAULT_VAD_MIN_NOISE_MS;
    int vad_delay_ms = DEFAULT_VAD_DELAY_MS;
    bool enable_ns = false; /**< WebRTC NS is off by default per ESP-SR speech recognition guidance */
    int afe_core = 1;
    int afe_priority = 5;
};

/**
 * @brief Single audio frame fetched from ESP-SR AFE (noise-suppressed & AGC-adjusted).
 *
 * Spans remain valid until the next call to Engine::fetch().
 */
struct FetchFrame {
    std::span<const int16_t> pcm;       /**< Enhanced 16kHz mono PCM frame */
    std::span<const int16_t> vad_cache; /**< Pre-speech cached samples delivered at speech onset */
    bool vad_speech = false;            /**< True while neural VAD detects active speech */
    float volume_dbfs = -100.0f;        /**< Mean square frame energy in dBFS */
};

/**
 * @brief Wake-word detection result returned by MultiNet7.
 */
struct Detection {
    int command_id = 0;
    std::string phrase;
    float probability = 0.0f;
};

/**
 * @brief RAII wrapper around ESP-SR AFE (NS + AGC + VADNet1) and MultiNet7 custom wake-word engine.
 *
 * Operates on 16kHz 16-bit mono PCM streams:
 *   1. Feed raw microphone frames via feed()
 *   2. Fetch cleaned frames + VAD state via fetch()
 *   3. In idle listening state, pass fetched PCM to detect_wake_word()
 *   4. After wake-up, use FetchFrame::vad_speech and FetchFrame::vad_cache to capture user utterance
 */
class Engine {
public:
    Engine() = default;
    ~Engine();

    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    [[nodiscard]] esp_err_t init(const Config &config = {});
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept { return afe_data_ != nullptr && mn_data_ != nullptr; }

    [[nodiscard]] size_t feed_chunk_samples() const noexcept { return feed_chunk_samples_; }
    [[nodiscard]] size_t fetch_chunk_samples() const noexcept { return fetch_chunk_samples_; }

    /**
     * @brief Feed one chunk of 16kHz mono PCM samples (length must equal feed_chunk_samples()).
     */
    void feed(std::span<const int16_t> samples) noexcept;

    /**
     * @brief Fetch one processed audio frame and neural VAD status from AFE.
     */
    [[nodiscard]] bool fetch(FetchFrame &out_frame, uint32_t timeout_ms = 200) noexcept;

    /**
     * @brief Run MultiNet7 wake-word detection on AFE-processed PCM samples.
     */
    [[nodiscard]] std::optional<Detection> detect_wake_word(std::span<const int16_t> afe_pcm);

    /**
     * @brief Reset AFE ring buffer, VAD state, and MultiNet internal state.
     */
    void reset() noexcept;

    /**
     * @brief Clean only MultiNet state (call when entering wake-word listening).
     */
    void reset_wake_detector() noexcept;

private:
    void *models_ = nullptr;
    const void *afe_iface_ = nullptr;
    void *afe_data_ = nullptr;
    const void *mn_iface_ = nullptr;
    void *mn_data_ = nullptr;
    bool mn_commands_allocated_ = false;

    size_t feed_chunk_samples_ = 0;
    size_t fetch_chunk_samples_ = 0;
    size_t mn_chunk_samples_ = 0;
    std::vector<int16_t> mn_accum_buf_;
};

} // namespace WakeWord
