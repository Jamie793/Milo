#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "astrbot.hpp"
#include "bsp.hpp"
#include "esp_err.h"
#include "llm.hpp"
#include "stt.hpp"
#include "tts.hpp"
#include "wake_word.hpp"

namespace VoiceAssistant {

inline constexpr uint32_t DEFAULT_LISTEN_TIMEOUT_MS = 6000;
inline constexpr uint32_t DEFAULT_FOLLOW_UP_TIMEOUT_MS = 5000;
inline constexpr uint32_t DEFAULT_MAX_SPEECH_MS = 12000;
inline constexpr uint32_t DEFAULT_MIN_SPEECH_MS = 350;
inline constexpr float DEFAULT_VAD_MIN_DBFS = -42.0f;
inline constexpr size_t DEFAULT_MAX_HISTORY_TURNS = 6;
inline constexpr size_t DEFAULT_MAX_HISTORY_BYTES = 6144;
inline constexpr size_t DEFAULT_PCM_BUFFER_BYTES = 65536;
inline constexpr size_t DEFAULT_PCM_PREBUFFER_BYTES = 0;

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
 * @brief Conversation backend selection.
 */
enum class BackendMode {
    DirectLLM = 0, /**< Direct OpenAI-compatible HTTP SSE LLM */
    AstrBot,       /**< Bidirectional WebSocket AstrBot Agent */
};

/**
 * @brief Aggregated configuration for the full streaming voice assistant loop.
 */
struct Config {
    BSP::MicConfig mic{};
    BSP::SpeakerConfig speaker{};
    WakeWord::Config wake_word{};

    STT::Config stt{};
    STT::Params stt_params{};

    BackendMode backend = BackendMode::DirectLLM;

    LLM::Config llm{};
    LLM::Params llm_params{};
    std::string system_prompt;

    AstrBot::Config astrbot{};

    TTS::Config tts{};
    TTS::Params tts_params{};

    uint32_t listen_timeout_ms = DEFAULT_LISTEN_TIMEOUT_MS;
    uint32_t follow_up_timeout_ms = DEFAULT_FOLLOW_UP_TIMEOUT_MS; /**< 0 disables continuous follow-up */
    uint32_t max_speech_ms = DEFAULT_MAX_SPEECH_MS;
    uint32_t min_speech_ms = DEFAULT_MIN_SPEECH_MS;
    float vad_min_dbfs = DEFAULT_VAD_MIN_DBFS; /**< Minimum frame energy to trigger speech capture */
    size_t max_history_turns = DEFAULT_MAX_HISTORY_TURNS;
    size_t max_history_bytes = DEFAULT_MAX_HISTORY_BYTES; /**< 0 disables byte-based history cap */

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

    /**
     * @brief Register an additional local hardware tool handler for AstrBot mode.
     *
     * Built-in tools (set_volume, get_device_status) are registered automatically.
     */
    void register_tool(std::string name, AstrBot::ToolHandler handler);

    /**
     * @brief Queue a text utterance directly (bypassing wake-word and STT).
     *
     * Executed in IdleListening state through the active backend and TTS pipeline.
     */
    [[nodiscard]] bool submit_text(std::string_view text);

    [[nodiscard]] esp_err_t start(const Config &config);
    void stop() noexcept;

    [[nodiscard]] State state() const noexcept;
    [[nodiscard]] bool is_running() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace VoiceAssistant
