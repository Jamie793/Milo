#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "esp_err.h"

namespace TTS {

namespace Detail {
struct HttpSession;
} // namespace Detail

inline constexpr std::string_view DEFAULT_CHAT_ENDPOINT_PATH = "/chat/completions";
inline constexpr std::string_view DEFAULT_SPEECH_ENDPOINT_PATH = "/audio/speech";
inline constexpr std::string_view DEFAULT_MODEL = "mimo-v2.5-tts-voicedesign";
inline constexpr uint32_t DEFAULT_SAMPLE_RATE = 24000;
inline constexpr int DEFAULT_TIMEOUT_MS = 60000;
inline constexpr int DEFAULT_RX_BUFFER_SIZE = 8192;
inline constexpr int DEFAULT_TX_BUFFER_SIZE = 2048;
inline constexpr size_t DEFAULT_MAX_SSE_LINE_SIZE = 64 * 1024;
inline constexpr size_t DEFAULT_MAX_RESPONSE_SIZE = 512 * 1024;

/** @brief Standard output audio formats supported by MiMo-V2.5-TTS and OpenAI TTS. */
namespace AudioFormat {
inline constexpr std::string_view PCM16 = "pcm16";
inline constexpr std::string_view PCM = "pcm";
inline constexpr std::string_view WAV = "wav";
inline constexpr std::string_view MP3 = "mp3";
} // namespace AudioFormat

/** @brief Wrapper for passing raw JSON literals (objects, arrays, etc.) as a custom parameter. */
struct RawJson {
    std::string json;
};

/**
 * @brief Strongly-typed value for arbitrary top-level JSON request parameters.
 *
 * Backed by std::variant with unambiguous constructors for bool, integral types,
 * floating-point types, strings, nullptr, and RawJson.
 */
class ParamValue {
public:
    using Storage = std::variant<std::monostate, bool, int64_t, double, std::string, RawJson>;

    ParamValue() = default;
    ParamValue(std::nullptr_t) : value_(std::monostate{}) {}
    ParamValue(bool v) : value_(v) {}
    ParamValue(int v) : value_(static_cast<int64_t>(v)) {}
    ParamValue(long v) : value_(static_cast<int64_t>(v)) {}
    ParamValue(long long v) : value_(static_cast<int64_t>(v)) {}
    ParamValue(unsigned int v) : value_(static_cast<int64_t>(v)) {}
    ParamValue(unsigned long v) : value_(static_cast<int64_t>(v)) {}
    ParamValue(float v) : value_(static_cast<double>(v)) {}
    ParamValue(double v) : value_(v) {}
    ParamValue(const char *v)
        : value_(v ? Storage{std::string(v)} : Storage{std::monostate{}}) {}
    ParamValue(std::string v) : value_(std::move(v)) {}
    ParamValue(std::string_view v) : value_(std::string(v)) {}
    ParamValue(RawJson v) : value_(std::move(v)) {}

    [[nodiscard]] const Storage &storage() const noexcept { return value_; }

private:
    Storage value_{std::monostate{}};
};

/** @brief TTS transport / API protocol mode. */
enum class ApiMode {
    ChatCompletions = 0, /**< POST /chat/completions (Xiaomi MiMo-V2.5-TTS / VoiceDesign / VoiceClone) */
    AudioSpeech,         /**< POST /audio/speech (OpenAI-compatible raw audio stream endpoint) */
};

/**
 * @brief Per-request TTS synthesis parameters (overrides Config defaults + custom JSON extensions).
 */
struct Params {
    std::optional<std::string> model;              /**< Per-request model override */
    std::optional<std::string> voice_prompt;       /**< Natural-language voice design prompt (user role in VoiceDesign) */
    std::optional<std::string> voice;              /**< Preset voice ID (e.g. "Mia" for mimo-v2.5-tts or OpenAI voices) */
    std::optional<std::string> audio_format;       /**< "pcm16", "pcm", "wav", "mp3" */
    std::optional<bool> optimize_text_preview;     /**< MiMo audio.optimize_text_preview flag */
    std::optional<float> speed;                    /**< Optional speaking speed (used by AudioSpeech or compatible APIs) */

    std::map<std::string, ParamValue> custom;      /**< Arbitrary top-level JSON key-value overrides */
    std::string extra_json;                        /**< Optional JSON object string merged into body */
};

/**
 * @brief Client configuration for connecting to a TTS endpoint.
 */
struct Config {
    std::string base_url;                          /**< e.g. "https://api.xiaomimimo.com/v1" */
    std::string api_key;                           /**< Bearer API key (empty disables Authorization header) */
    std::string model{DEFAULT_MODEL};              /**< Default model name, e.g. "mimo-v2.5-tts-voicedesign" */
    ApiMode api_mode = ApiMode::ChatCompletions;   /**< Protocol mode */
    std::string endpoint_path;                     /**< Empty auto-selects path by api_mode */

    std::string voice_prompt;                      /**< Default voice design / style instruction (user role) */
    std::string voice;                             /**< Optional default preset voice ID (e.g. "Chloe", "苏打", "冰糖") */
    std::string audio_format{AudioFormat::PCM16};  /**< Default output format ("pcm16" recommended for streaming) */
    std::optional<bool> optimize_text_preview;     /**< Optional MiMo audio.optimize_text_preview flag (omitted if unset) */

    int timeout_ms = DEFAULT_TIMEOUT_MS;
    int rx_buffer_size = DEFAULT_RX_BUFFER_SIZE;
    int tx_buffer_size = DEFAULT_TX_BUFFER_SIZE;
    size_t max_sse_line_size = DEFAULT_MAX_SSE_LINE_SIZE;
    size_t max_response_size = DEFAULT_MAX_RESPONSE_SIZE;

    std::string cert_pem;                          /**< Custom root CA PEM; empty uses ESP CRT bundle for HTTPS */
    bool skip_cert_common_name_check = false;

    std::map<std::string, std::string> extra_headers; /**< Additional HTTP headers */
};

/** @brief Token usage statistics reported by the API. */
struct Usage {
    int prompt_tokens = 0;
    int completion_tokens = 0;
    int total_tokens = 0;
};

/** @brief Streaming event types delivered to StreamCallback. */
enum class StreamEventType {
    Audio = 0,     /**< Decoded audio bytes chunk (PCM16/WAV/MP3 per audio_format) */
    Transcript,    /**< Optional text transcript delta returned alongside audio */
    Usage,         /**< Token usage statistics chunk */
    Done,          /**< Synthesis stream completed cleanly */
    Error,         /**< HTTP, network, or API error */
};

/**
 * @brief Streaming event payload passed to StreamCallback.
 *
 * Views (audio, transcript, finish_reason, error_message) are valid only during callback invocation.
 */
struct StreamEvent {
    StreamEventType type = StreamEventType::Audio;
    std::span<const uint8_t> audio;
    std::string_view transcript;
    std::string_view finish_reason;
    std::string_view error_message;
    Usage usage;
    bool has_usage = false;
    int http_status = 0;
};

/**
 * @brief Non-streaming synthesis response.
 */
struct Response {
    std::vector<uint8_t> audio;
    std::string transcript;
    std::string finish_reason;
    Usage usage;
    bool has_usage = false;
    int http_status = 0;
    std::string error_message;
};

/**
 * @brief Callback invoked for each streaming TTS event.
 * @return true to continue streaming, false to abort the request immediately.
 */
using StreamCallback = std::function<bool(const StreamEvent &event)>;

/**
 * @brief Configurable TTS client supporting Xiaomi MiMo-V2.5-TTS-VoiceDesign and OpenAI-compatible APIs.
 */
class Client {
public:
    explicit Client(Config config);
    ~Client();

    Client(const Client &) = delete;
    Client &operator=(const Client &) = delete;
    Client(Client &&) noexcept;
    Client &operator=(Client &&) noexcept;

    [[nodiscard]] const Config &config() const noexcept { return config_; }
    [[nodiscard]] Config &config() noexcept { return config_; }

    /**
     * @brief Close any cached keep-alive HTTP/TLS connection.
     */
    void close_connection() noexcept;

    /**
     * @brief Synthesize speech with streaming audio delivery (recommended for ESP32).
     *
     * @param text      Target text to speak.
     * @param on_event  Callback receiving decoded audio chunks and terminal status.
     * @param params    Optional per-request overrides (voice_prompt, format, custom JSON, etc.).
     * @return ESP_OK on clean completion or user-requested abort; error code otherwise.
     */
    [[nodiscard]] esp_err_t synthesize_stream(std::string_view text,
                                              StreamCallback on_event,
                                              const Params &params = {}) const;

    /**
     * @brief Synthesize speech and collect the complete audio payload in memory.
     *
     * @param text          Target text to speak.
     * @param out_response  Output response containing decoded audio bytes and metadata.
     * @param params        Optional per-request overrides.
     * @return ESP_OK on success; error code otherwise (inspect out_response.error_message / http_status).
     */
    [[nodiscard]] esp_err_t synthesize(std::string_view text,
                                       Response &out_response,
                                       const Params &params = {}) const;

private:
    Config config_;
    mutable std::unique_ptr<Detail::HttpSession> session_;
};

} // namespace TTS
