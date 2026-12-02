#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "esp_err.h"

namespace AstrBot {

inline constexpr int DEFAULT_TIMEOUT_MS = 60000;
inline constexpr int DEFAULT_RECONNECT_TIMEOUT_MS = 5000;
inline constexpr int DEFAULT_PING_INTERVAL_SEC = 20;
inline constexpr size_t DEFAULT_MAX_FRAME_SIZE = 32 * 1024;
inline constexpr int DEFAULT_WS_BUFFER_SIZE = 4096;
inline constexpr int DEFAULT_WS_TASK_STACK = 8192;

/**
 * @brief Client configuration for connecting to an AstrBot Milo WebSocket adapter.
 */
struct Config {
    std::string ws_url;
    std::string device_id = "milo_01";
    std::string token;

    int timeout_ms = DEFAULT_TIMEOUT_MS;
    int reconnect_timeout_ms = DEFAULT_RECONNECT_TIMEOUT_MS;
    int ping_interval_sec = DEFAULT_PING_INTERVAL_SEC;
    int ws_buffer_size = DEFAULT_WS_BUFFER_SIZE;
    int ws_task_stack = DEFAULT_WS_TASK_STACK;
    size_t max_frame_size = DEFAULT_MAX_FRAME_SIZE;

    std::optional<std::string> ca_cert_pem; /**< Optional CA cert for wss:// */
};

/**
 * @brief Streaming event types emitted during a single chat turn.
 */
enum class StreamEventType {
    Delta,  /**< Incremental spoken text chunk */
    Status, /**< Agent status update (e.g. tool_calling) */
    Done,   /**< Turn finished cleanly */
    Error,  /**< Transport or server error */
};

/**
 * @brief Event payload passed to the chat_stream callback.
 */
struct StreamEvent {
    StreamEventType type = StreamEventType::Delta;
    std::string_view text;  /**< Delta text, status state, or error message */
    std::string_view tool;  /**< Optional tool name when type == Status */
};

/** @brief Streaming callback. Return false to cancel the active turn early. */
using StreamCallback = std::function<bool(const StreamEvent &event)>;

/**
 * @brief Result returned by a local hardware tool handler.
 */
struct ToolResult {
    bool ok = false;
    std::string result_json = "{}"; /**< Valid JSON object string */
    std::string error;              /**< Optional error description when ok == false */
};

/** @brief Local hardware tool handler invoked with the raw JSON arguments object string. */
using ToolHandler = std::function<ToolResult(std::string_view args_json)>;

/** @brief Callback invoked when AstrBot pushes a proactive speak message. */
using SpeakCallback = std::function<void(std::string_view text)>;

/**
 * @brief Bidirectional WebSocket client for AstrBot v4 Milo Platform Adapter.
 *
 * Manages automatic reconnection, device authentication, capability advertisement,
 * streaming chat turns, asynchronous hardware tool_call RPC execution, and proactive
 * speak notifications.
 */
class Client {
public:
    explicit Client(Config config);
    ~Client();

    Client(const Client &) = delete;
    Client &operator=(const Client &) = delete;
    Client(Client &&other) noexcept;
    Client &operator=(Client &&other) noexcept;

    /**
     * @brief Register a local hardware tool handler.
     *
     * Should be called before start() so the capability is advertised in the initial
     * auth frame (re-calling after start() also updates the registry).
     */
    void register_tool(std::string name, ToolHandler handler);

    /**
     * @brief Set callback for proactive speak notifications from AstrBot.
     */
    void set_speak_callback(SpeakCallback callback);

    /**
     * @brief Start the WebSocket client and tool worker task.
     */
    [[nodiscard]] esp_err_t start();

    /**
     * @brief Stop the WebSocket client and release runtime resources.
     */
    void stop() noexcept;

    [[nodiscard]] bool is_connected() const noexcept;
    [[nodiscard]] bool is_authenticated() const noexcept;

    /**
     * @brief Send a user utterance and stream AstrBot's response chunks.
     */
    [[nodiscard]] esp_err_t chat_stream(std::string_view user_text,
                                        const StreamCallback &on_event);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace AstrBot
