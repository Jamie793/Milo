#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "esp_err.h"
#include "inmp441.hpp"
#include "llm.hpp"
#include "max98357a.hpp"
#include "stt.hpp"
#include "tts.hpp"
#include "wake_word.hpp"

namespace VoiceAssistant {

inline constexpr uint32_t DEFAULT_LISTEN_TIMEOUT_MS = 6000;
inline constexpr uint32_t DEFAULT_FOLLOW_UP_TIMEOUT_MS = 5000;
inline constexpr uint32_t DEFAULT_MAX_SPEECH_MS = 12000;
inline constexpr uint32_t DEFAULT_MIN_SPEECH_MS = 250;
inline constexpr size_t DEFAULT_MAX_HISTORY_TURNS = 6;
inline constexpr size_t DEFAULT_PCM_BUFFER_BYTES = 65536;
inline constexpr size_t DEFAULT_PCM_PREBUFFER_BYTES = 12288;

/**
 * @brief High-level runtime state of the voice assistant closed loop.
 */
enum class State {
    Stopped = 0,
    IdleListening,
    ListeningSpeech,
    Transcribing,
    ThinkingAndSpeaking,
};

/**
 * @brief Aggregated configuration for the full streaming voice assistant loop.
 */
struct Config {
    INMP441::Config mic{};
    MAX98357A::Config speaker{};
    WakeWord::Config wake_word{};

    STT::Config stt{};
    STT::Params stt_params{};

    LLM::Config llm{};
    LLM::Params llm_params{};
    std::string system_prompt;

    TTS::Config tts{};
    TTS::Params tts_params{};

    uint32_t listen_timeout_ms = DEFAULT_LISTEN_TIMEOUT_MS;
    uint32_t follow_up_timeout_ms = DEFAULT_FOLLOW_UP_TIMEOUT_MS; /**< 0 disables continuous follow-up */
    uint32_t max_speech_ms = DEFAULT_MAX_SPEECH_MS;
    uint32_t min_speech_ms = DEFAULT_MIN_SPEECH_MS;
    size_t max_history_turns = DEFAULT_MAX_HISTORY_TURNS;

    size_t pcm_buffer_bytes = DEFAULT_PCM_BUFFER_BYTES;
    size_t pcm_prebuffer_bytes = DEFAULT_PCM_PREBUFFER_BYTES;
};

/**
 * @brief Full-streaming voice assistant orchestrator:
 *        INMP441 -> ESP-SR AFE/MultiNet7/VADNet1 -> Streaming STT -> Streaming LLM
 *        -> Streaming Sentence Splitter -> Concurrent Streaming TTS -> MAX98357A.
 */
class Assistant {
public:
    Assistant();
    ~Assistant();

    Assistant(const Assistant &) = delete;
    Assistant &operator=(const Assistant &) = delete;

    [[nodiscard]] esp_err_t start(const Config &config);
    void stop() noexcept;

    [[nodiscard]] State state() const noexcept;
    [[nodiscard]] bool is_running() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace VoiceAssistant
