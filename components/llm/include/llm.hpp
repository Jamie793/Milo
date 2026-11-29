#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "esp_err.h"

namespace LLM {

inline constexpr std::string_view default_endpoint_path = "/chat/completions";
inline constexpr int default_timeout_ms = 30000;
inline constexpr int default_rx_buffer_size = 2048;
inline constexpr int default_tx_buffer_size = 2048;
inline constexpr size_t default_max_sse_line_size = 32 * 1024;
inline constexpr size_t default_max_response_size = 128 * 1024;

/** @brief Standard OpenAI-compatible chat message roles. */
namespace Role {
inline constexpr std::string_view system = "system";
inline constexpr std::string_view user = "user";
inline constexpr std::string_view assistant = "assistant";
inline constexpr std::string_view tool = "tool";
inline constexpr std::string_view developer = "developer";
} // namespace Role

/** @brief Chat message entry. */
struct Message {
    std::string role;
    std::string content;

    [[nodiscard]] static Message system(std::string_view text)
    {
        return {std::string(Role::system), std::string(text)};
    }
    [[nodiscard]] static Message user(std::string_view text)
    {
        return {std::string(Role::user), std::string(text)};
    }
    [[nodiscard]] static Message assistant(std::string_view text)
    {
        return {std::string(Role::assistant), std::string(text)};
    }
    [[nodiscard]] static Message tool(std::string_view text)
    {
        return {std::string(Role::tool), std::string(text)};
    }
};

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

/**
 * @brief LLM generation parameters (standard fields + arbitrary custom JSON extensions).
 */
struct Params {
    std::optional<std::string> model;          /**< Per-request model override */
    std::optional<float> temperature;
    std::optional<float> top_p;
    std::optional<int> max_tokens;
    std::optional<float> presence_penalty;
    std::optional<float> frequency_penalty;
    std::optional<int> seed;
    std::vector<std::string> stop;             /**< Optional stop sequences */
    std::optional<std::string> user;           /**< Optional end-user identifier */

    std::map<std::string, ParamValue> custom;  /**< Arbitrary top-level JSON key-value overrides */
    std::string extra_json;                    /**< Optional JSON object string merged into body */
};

/**
 * @brief Client configuration for connecting to an OpenAI-compatible LLM endpoint.
 */
struct Config {
    std::string base_url;                      /**< e.g. "https://api.openai.com/v1" */
    std::string api_key;                       /**< Bearer API key (empty disables Authorization header) */
    std::string model;                         /**< Default model name */
    std::string endpoint_path{default_endpoint_path};

    int timeout_ms = default_timeout_ms;
    int rx_buffer_size = default_rx_buffer_size;
    int tx_buffer_size = default_tx_buffer_size;
    size_t max_sse_line_size = default_max_sse_line_size;
    size_t max_response_size = default_max_response_size;

    std::string cert_pem;                      /**< Custom root CA PEM; empty uses ESP CRT bundle for HTTPS */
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
    Content = 0,   /**< Assistant reply text delta */
    Reasoning,     /**< Reasoning/thinking text delta (e.g. DeepSeek-R1, Qwen) */
    Usage,         /**< Token usage statistics chunk */
    Done,          /**< Stream completed cleanly */
    Error,         /**< HTTP, network, or API error */
};

/**
 * @brief Streaming event payload passed to StreamCallback.
 *
 * std::string_view fields are valid for the duration of the callback invocation.
 */
struct StreamEvent {
    StreamEventType type = StreamEventType::Content;
    std::string_view delta;
    std::string_view finish_reason;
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

/** @brief Chat completion request payload. */
struct ChatRequest {
    std::vector<Message> messages;
    std::optional<Params> params;
};

/** @brief Non-streaming chat completion response. */
struct Response {
    std::string content;
    std::string reasoning_content;
    std::string finish_reason;
    std::string error_message;
    Usage usage;
    bool has_usage = false;
    int http_status = 0;
};

/**
 * @brief RAII OpenAI-compatible LLM client supporting HTTP/HTTPS, custom params, and SSE streaming.
 */
class Client {
public:
    Client() = default;
    explicit Client(Config config);
    ~Client() = default;

    Client(const Client &) = default;
    Client &operator=(const Client &) = default;
    Client(Client &&) noexcept = default;
    Client &operator=(Client &&) noexcept = default;

    void set_config(Config config);
    [[nodiscard]] const Config &config() const noexcept { return config_; }

    void set_base_url(std::string base_url);
    void set_api_key(std::string api_key);
    void set_model(std::string model);
    void set_default_params(Params params);
    void clear_default_params() noexcept;

    /**
     * @brief Perform a streaming chat completion request (SSE, forces "stream": true).
     */
    [[nodiscard]] esp_err_t chat_stream(const ChatRequest &request,
                                        const StreamCallback &callback) const;

    [[nodiscard]] esp_err_t chat_stream(std::span<const Message> messages,
                                        const StreamCallback &callback,
                                        const std::optional<Params> &params = std::nullopt) const;

    /**
     * @brief Convenience single-turn streaming chat request.
     */
    [[nodiscard]] esp_err_t chat_stream_simple(std::string_view user_prompt,
                                               const StreamCallback &callback,
                                               std::string_view system_prompt = {},
                                               const std::optional<Params> &params = std::nullopt) const;

    /**
     * @brief Perform a non-streaming chat completion request (forces "stream": false).
     */
    [[nodiscard]] esp_err_t chat(const ChatRequest &request, Response &out_response) const;

    [[nodiscard]] esp_err_t chat(std::span<const Message> messages,
                                 Response &out_response,
                                 const std::optional<Params> &params = std::nullopt) const;

private:
    Config config_;
    std::optional<Params> default_params_;
};

} // namespace LLM
