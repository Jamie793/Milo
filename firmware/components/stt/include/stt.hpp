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

namespace STT {

namespace Detail {
struct HttpSession;
} // namespace Detail

inline constexpr std::string_view DEFAULT_ENDPOINT_PATH = "/audio/transcriptions";
inline constexpr std::string_view DEFAULT_CHAT_ENDPOINT_PATH = "/chat/completions";
inline constexpr std::string_view DEFAULT_FILENAME = "audio.wav";
inline constexpr std::string_view DEFAULT_CONTENT_TYPE = "audio/wav";
inline constexpr int DEFAULT_TIMEOUT_MS = 30000;
inline constexpr int DEFAULT_RX_BUFFER_SIZE = 2048;
inline constexpr int DEFAULT_TX_BUFFER_SIZE = 4096;
inline constexpr size_t DEFAULT_MAX_SSE_LINE_SIZE = 32 * 1024;
inline constexpr size_t DEFAULT_MAX_RESPONSE_SIZE = 128 * 1024;

/** @brief Standard OpenAI-compatible audio transcription response formats. */
namespace ResponseFormat {
inline constexpr std::string_view JSON = "json";
inline constexpr std::string_view TEXT = "text";
inline constexpr std::string_view SRT = "srt";
inline constexpr std::string_view VERBOSE_JSON = "verbose_json";
inline constexpr std::string_view VTT = "vtt";
} // namespace ResponseFormat

/**
 * @brief Strongly-typed value for arbitrary custom multipart form fields.
 *
 * Backed by std::variant with unambiguous constructors for bool, integral types,
 * floating-point types, and strings. Serialized as UTF-8 text in multipart/form-data.
 */
class ParamValue {
public:
    using Storage = std::variant<bool, int64_t, double, std::string>;

    ParamValue() : value_(std::string{}) {}
    ParamValue(bool v) : value_(v) {}
    ParamValue(int v) : value_(static_cast<int64_t>(v)) {}
    ParamValue(long v) : value_(static_cast<int64_t>(v)) {}
    ParamValue(long long v) : value_(static_cast<int64_t>(v)) {}
    ParamValue(unsigned int v) : value_(static_cast<int64_t>(v)) {}
    ParamValue(unsigned long v) : value_(static_cast<int64_t>(v)) {}
    ParamValue(float v) : value_(static_cast<double>(v)) {}
    ParamValue(double v) : value_(v) {}
    ParamValue(const char *v) : value_(v ? std::string{v} : std::string{}) {}
    ParamValue(std::string v) : value_(std::move(v)) {}
    ParamValue(std::string_view v) : value_(std::string{v}) {}

    [[nodiscard]] const Storage &storage() const noexcept { return value_; }

private:
    Storage value_;
};

/**
 * @brief STT transcription parameters (standard OpenAI fields + custom multipart fields).
 */
struct Params {
    std::optional<std::string> model;                   /**< Per-request model override */
    std::optional<std::string> language;                /**< ISO-639-1 language code, e.g. "zh", "en" */
    std::optional<std::string> prompt;                  /**< Optional text prompt to guide recognition */
    std::optional<std::string> response_format;         /**< "json", "text", "srt", "verbose_json", "vtt" */
    std::optional<float> temperature;                   /**< Sampling temperature between 0 and 1 */
    std::vector<std::string> timestamp_granularities;   /**< e.g. {"word"}, {"segment"} */

    std::map<std::string, ParamValue> custom;           /**< Arbitrary custom multipart form fields */
};

/** @brief OpenAI-compatible STT transport / API protocol mode. */
enum class ApiMode {
    AudioTranscriptions = 0, /**< POST /audio/transcriptions (multipart/form-data: Whisper / Groq / SiliconFlow / OpenAI) */
    ChatCompletions,         /**< POST /chat/completions (JSON input_audio base64: Xiaomi MiMo-V2.5-ASR / Qwen-ASR / GPT-4o-audio) */
};

/**
 * @brief Client configuration for connecting to an OpenAI-compatible STT endpoint.
 */
struct Config {
    std::string base_url;                               /**< e.g. "https://api.openai.com/v1" */
    std::string api_key;                                /**< Bearer API key (empty disables Authorization header) */
    std::string model;                                  /**< Default model name, e.g. "whisper-1" or "mimo-v2.5-asr" */
    ApiMode api_mode = ApiMode::AudioTranscriptions;    /**< Protocol mode */
    std::string endpoint_path;                          /**< Empty auto-selects path by api_mode */

    int timeout_ms = DEFAULT_TIMEOUT_MS;
    int rx_buffer_size = DEFAULT_RX_BUFFER_SIZE;
    int tx_buffer_size = DEFAULT_TX_BUFFER_SIZE;
    size_t max_sse_line_size = DEFAULT_MAX_SSE_LINE_SIZE;
    size_t max_response_size = DEFAULT_MAX_RESPONSE_SIZE;

    std::string cert_pem;                               /**< Custom root CA PEM; empty uses ESP CRT bundle for HTTPS */
    bool skip_cert_common_name_check = false;

    std::map<std::string, std::string> extra_headers;   /**< Additional HTTP headers */
};

/** @brief Encoded audio payload (WAV, MP3, OGG, FLAC, M4A, etc.) for transcription. */
struct AudioData {
    std::span<const uint8_t> data;
    std::string filename{DEFAULT_FILENAME};
    std::string content_type{DEFAULT_CONTENT_TYPE};
};

/** @brief Raw linear PCM audio format descriptor (used to wrap PCM as WAV zero-copy). */
struct PcmFormat {
    uint32_t sample_rate = 16000;
    uint16_t channels = 1;
    uint16_t bits_per_sample = 16;
};

/** @brief Usage statistics reported by the STT API (duration or token based). */
struct Usage {
    std::string type;                                   /**< e.g. "duration" or "tokens" */
    double seconds = 0.0;
    int input_tokens = 0;
    int output_tokens = 0;
    int total_tokens = 0;
};

/** @brief Streaming event types delivered to StreamCallback. */
enum class StreamEventType {
    Delta = 0,     /**< Incremental transcript text delta */
    Usage,         /**< Usage statistics chunk */
    Done,          /**< Stream completed cleanly */
    Error,         /**< HTTP, network, or API error */
};

/**
 * @brief Streaming event payload passed to StreamCallback.
 *
 * std::string_view fields are valid for the duration of the callback invocation.
 */
struct StreamEvent {
    StreamEventType type = StreamEventType::Delta;
    std::string_view delta;
    Usage usage;
    bool has_usage = false;
    int http_status = 0;
};

/**
 * @brief Streaming callback invoked for each received SSE event.
 *
 * @return true to continue streaming, false to abort the stream immediately.
 */
using StreamCallback = std::function<bool(const StreamEvent &event)>;

/** @brief Transcription request payload. */
struct TranscribeRequest {
    AudioData audio;
    std::optional<Params> params;
};

/** @brief Non-streaming transcription response. */
struct Response {
    std::string text;
    std::string language;
    std::optional<double> duration;
    std::string error_message;
    Usage usage;
    bool has_usage = false;
    int http_status = 0;
};

/**
 * @brief RAII OpenAI-compatible STT client supporting HTTP/HTTPS, custom params, zero-copy WAV upload, and SSE streaming.
 */
class Client {
public:
    Client();
    explicit Client(Config config);
    ~Client();

    Client(const Client &) = delete;
    Client &operator=(const Client &) = delete;
    Client(Client &&) noexcept;
    Client &operator=(Client &&) noexcept;

    void set_config(Config config);
    [[nodiscard]] const Config &config() const noexcept { return config_; }

    void set_base_url(std::string base_url);
    void set_api_key(std::string api_key);
    void set_model(std::string model);
    void set_default_params(Params params);
    void clear_default_params() noexcept;

    /**
     * @brief Close any cached keep-alive HTTP/TLS connection.
     */
    void close_connection() noexcept;

    /**
     * @brief Perform a non-streaming audio transcription request.
     */
    [[nodiscard]] esp_err_t transcribe(const TranscribeRequest &request,
                                       Response &out_response) const;

    [[nodiscard]] esp_err_t transcribe(const AudioData &audio,
                                       Response &out_response,
                                       const std::optional<Params> &params = std::nullopt) const;

    /**
     * @brief Perform a non-streaming transcription from raw PCM bytes (wrapped in WAV header zero-copy).
     */
    [[nodiscard]] esp_err_t transcribe_pcm(std::span<const uint8_t> pcm_data,
                                           const PcmFormat &format,
                                           Response &out_response,
                                           const std::optional<Params> &params = std::nullopt) const;

    [[nodiscard]] esp_err_t transcribe_pcm(std::span<const int16_t> pcm_samples,
                                           const PcmFormat &format,
                                           Response &out_response,
                                           const std::optional<Params> &params = std::nullopt) const;

    /**
     * @brief Perform a streaming audio transcription request (SSE, forces stream=true).
     */
    [[nodiscard]] esp_err_t transcribe_stream(const TranscribeRequest &request,
                                              const StreamCallback &callback) const;

    [[nodiscard]] esp_err_t transcribe_stream(const AudioData &audio,
                                              const StreamCallback &callback,
                                              const std::optional<Params> &params = std::nullopt) const;

    /**
     * @brief Perform a streaming transcription from raw PCM bytes (wrapped in WAV header zero-copy).
     */
    [[nodiscard]] esp_err_t transcribe_pcm_stream(std::span<const uint8_t> pcm_data,
                                                  const PcmFormat &format,
                                                  const StreamCallback &callback,
                                                  const std::optional<Params> &params = std::nullopt) const;

    [[nodiscard]] esp_err_t transcribe_pcm_stream(std::span<const int16_t> pcm_samples,
                                                  const PcmFormat &format,
                                                  const StreamCallback &callback,
                                                  const std::optional<Params> &params = std::nullopt) const;

private:
    Config config_;
    std::optional<Params> default_params_;
    mutable std::unique_ptr<Detail::HttpSession> session_;
};

} // namespace STT
