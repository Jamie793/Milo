#include "astrbot.hpp"
#include "astrbot_internal.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <type_traits>
#include <utility>
#include <vector>

#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif

namespace AstrBot {

namespace {

constexpr const char *TAG = "astrbot";
constexpr uint8_t WS_OPCODE_CONT = 0x00;
constexpr uint8_t WS_OPCODE_TEXT = 0x01;
constexpr uint8_t WS_OPCODE_CONTROL_MIN = 0x08;
constexpr int WS_SEND_TIMEOUT_MS = 5000;
constexpr int AUTH_WAIT_MS = 3000;
constexpr uint32_t TOOL_WORKER_STACK_SIZE = 6144;
constexpr UBaseType_t TOOL_WORKER_PRIORITY = 5;
constexpr size_t MAX_TOOL_QUEUE_SIZE = 8;

struct SemaphoreDeleter {
    void operator()(SemaphoreHandle_t sem) const noexcept
    {
        if (sem) {
            vSemaphoreDelete(sem);
        }
    }
};
using SemaphorePtr = std::unique_ptr<std::remove_pointer_t<SemaphoreHandle_t>, SemaphoreDeleter>;

[[nodiscard]] int64_t now_ms() noexcept
{
    return esp_timer_get_time() / 1000;
}

[[nodiscard]] bool is_wss_url(std::string_view url) noexcept
{
    constexpr std::string_view WSS_PREFIX = "wss://";
    if (url.size() < WSS_PREFIX.size()) {
        return false;
    }
    return std::ranges::equal(
        url.substr(0, WSS_PREFIX.size()),
        WSS_PREFIX,
        [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) == b;
        });
}

class MutexGuard {
public:
    explicit MutexGuard(SemaphoreHandle_t mutex) noexcept : mutex_(mutex)
    {
        if (mutex_) {
            xSemaphoreTake(mutex_, portMAX_DELAY);
        }
    }
    ~MutexGuard()
    {
        if (mutex_) {
            xSemaphoreGive(mutex_);
        }
    }
    MutexGuard(const MutexGuard &) = delete;
    MutexGuard &operator=(const MutexGuard &) = delete;

private:
    SemaphoreHandle_t mutex_ = nullptr;
};

struct OwnedStreamEvent {
    StreamEventType type = StreamEventType::Delta;
    std::string text;
    std::string tool;
};

struct PendingToolCall {
    std::string call_id;
    std::string name;
    std::string args_json;
};

} // namespace

struct Client::Impl {
    Config config;

    esp_websocket_client_handle_t ws = nullptr;
    std::atomic<bool> running{false};
    std::atomic<bool> connected{false};
    std::atomic<bool> authenticated{false};
    std::atomic<uint32_t> turn_seq{0};

    SemaphorePtr state_mutex;
    SemaphorePtr send_mutex;
    SemaphorePtr chat_mutex;
    SemaphorePtr auth_sem;

    // Active turn event queue
    SemaphorePtr turn_mutex;
    SemaphorePtr turn_notify;
    std::string active_turn_id;
    std::deque<OwnedStreamEvent> turn_queue;

    // Tool worker queue & registry
    SemaphorePtr tool_mutex;
    SemaphorePtr tool_notify;
    SemaphorePtr tool_worker_done;
    TaskHandle_t tool_worker_task = nullptr;
    std::map<std::string, ToolHandler> tools;
    std::deque<PendingToolCall> tool_queue;

    SpeakCallback speak_callback;

    // Fragment reassembly buffer (only accessed on WS event callback task)
    std::string rx_buf;
    bool rx_in_text_frame = false;
    bool rx_overflow = false;

    explicit Impl(Config cfg) : config(std::move(cfg))
    {
        state_mutex.reset(xSemaphoreCreateMutex());
        send_mutex.reset(xSemaphoreCreateMutex());
        chat_mutex.reset(xSemaphoreCreateMutex());
        auth_sem.reset(xSemaphoreCreateBinary());
        turn_mutex.reset(xSemaphoreCreateMutex());
        turn_notify.reset(xSemaphoreCreateBinary());
        tool_mutex.reset(xSemaphoreCreateMutex());
        tool_notify.reset(xSemaphoreCreateBinary());
        tool_worker_done.reset(xSemaphoreCreateBinary());
    }

    ~Impl() { stop(); }

    [[nodiscard]] bool sync_primitives_ready() const noexcept
    {
        return state_mutex && send_mutex && chat_mutex && auth_sem && turn_mutex &&
               turn_notify && tool_mutex && tool_notify && tool_worker_done;
    }

    // Must NOT be called from ws_event_handler (which already holds esp_websocket_client's
    // internal lock); calling send_mutex there would invert lock order with send_text_frame().
    [[nodiscard]] bool send_text_frame(std::string_view payload)
    {
        if (payload.empty() || !authenticated.load(std::memory_order_acquire)) {
            return false;
        }
        MutexGuard lock{send_mutex.get()};
        if (!ws || !connected.load(std::memory_order_acquire) ||
            !authenticated.load(std::memory_order_acquire)) {
            return false;
        }
        const int written = esp_websocket_client_send_text(
            ws,
            payload.data(),
            static_cast<int>(payload.size()),
            pdMS_TO_TICKS(WS_SEND_TIMEOUT_MS));
        return written >= 0;
    }

    // Only called from ws_event_handler on the websocket task (client->lock already held).
    [[nodiscard]] bool send_text_from_ws_task(std::string_view payload)
    {
        if (!ws || payload.empty()) {
            return false;
        }
        const int written = esp_websocket_client_send_text(
            ws,
            payload.data(),
            static_cast<int>(payload.size()),
            pdMS_TO_TICKS(WS_SEND_TIMEOUT_MS));
        return written >= 0;
    }

    void push_turn_event(OwnedStreamEvent ev)
    {
        {
            MutexGuard lock{turn_mutex.get()};
            if (active_turn_id.empty()) {
                return;
            }
            turn_queue.push_back(std::move(ev));
        }
        xSemaphoreGive(turn_notify.get());
    }

    void send_auth_frame()
    {
        std::vector<std::string> caps;
        {
            MutexGuard lock{tool_mutex.get()};
            caps.reserve(tools.size());
            for (const auto &[name, _] : tools) {
                caps.push_back(name);
            }
        }
        const std::string frame =
            Detail::build_auth_frame(config.device_id, config.token, caps);
        if (!send_text_from_ws_task(frame)) {
            ESP_LOGW(TAG, "Failed to send auth frame");
        }
    }

    void handle_disconnect_locked(const char *reason)
    {
        connected.store(false, std::memory_order_release);
        authenticated.store(false, std::memory_order_release);
        (void)xSemaphoreTake(auth_sem.get(), 0);
        rx_buf.clear();
        rx_in_text_frame = false;
        rx_overflow = false;
        ESP_LOGW(TAG, "WebSocket disconnected (%s)", reason);
        push_turn_event(OwnedStreamEvent{
            .type = StreamEventType::Error,
            .text = reason,
            .tool = {},
        });
    }

    void handle_parsed_frame(Detail::ServerFrame frame)
    {
        switch (frame.type) {
        case Detail::ServerFrameType::AuthOk:
            authenticated.store(true, std::memory_order_release);
            xSemaphoreGive(auth_sem.get());
            ESP_LOGI(TAG, "Authenticated with AstrBot as '%s'", config.device_id.c_str());
            break;

        case Detail::ServerFrameType::AuthError:
            authenticated.store(false, std::memory_order_release);
            xSemaphoreGive(auth_sem.get());
            ESP_LOGE(TAG, "AstrBot auth rejected: %s", frame.message.c_str());
            break;

        case Detail::ServerFrameType::Delta: {
            MutexGuard lock{turn_mutex.get()};
            if (!active_turn_id.empty() &&
                (frame.turn_id.empty() || frame.turn_id == active_turn_id)) {
                turn_queue.push_back(OwnedStreamEvent{
                    .type = StreamEventType::Delta,
                    .text = std::move(frame.text),
                    .tool = {},
                });
                xSemaphoreGive(turn_notify.get());
            }
            break;
        }

        case Detail::ServerFrameType::Status: {
            MutexGuard lock{turn_mutex.get()};
            if (!active_turn_id.empty() &&
                (frame.turn_id.empty() || frame.turn_id == active_turn_id)) {
                turn_queue.push_back(OwnedStreamEvent{
                    .type = StreamEventType::Status,
                    .text = std::move(frame.state),
                    .tool = std::move(frame.tool),
                });
                xSemaphoreGive(turn_notify.get());
            }
            break;
        }

        case Detail::ServerFrameType::Done: {
            MutexGuard lock{turn_mutex.get()};
            if (!active_turn_id.empty() &&
                (frame.turn_id.empty() || frame.turn_id == active_turn_id)) {
                turn_queue.push_back(OwnedStreamEvent{
                    .type = StreamEventType::Done,
                    .text = {},
                    .tool = {},
                });
                xSemaphoreGive(turn_notify.get());
            }
            break;
        }

        case Detail::ServerFrameType::Error: {
            MutexGuard lock{turn_mutex.get()};
            if (!active_turn_id.empty() &&
                (frame.turn_id.empty() || frame.turn_id == active_turn_id)) {
                turn_queue.push_back(OwnedStreamEvent{
                    .type = StreamEventType::Error,
                    .text = std::move(frame.message),
                    .tool = {},
                });
                xSemaphoreGive(turn_notify.get());
            }
            break;
        }

        case Detail::ServerFrameType::ToolCall: {
            // Also notify active turn to refresh read timeout during local execution
            push_turn_event(OwnedStreamEvent{
                .type = StreamEventType::Status,
                .text = "tool_executing",
                .tool = frame.tool,
            });
            bool enqueued = false;
            {
                MutexGuard lock{tool_mutex.get()};
                if (tool_queue.size() < MAX_TOOL_QUEUE_SIZE) {
                    tool_queue.push_back(PendingToolCall{
                        .call_id = std::move(frame.call_id),
                        .name = std::move(frame.tool),
                        .args_json = std::move(frame.args_json),
                    });
                    enqueued = true;
                }
            }
            if (enqueued) {
                xSemaphoreGive(tool_notify.get());
            } else {
                ESP_LOGW(TAG, "Tool queue full, rejecting tool_call '%s'", frame.tool.c_str());
                const ToolResult busy{
                    .ok = false,
                    .result_json = "{}",
                    .error = "device tool queue busy",
                };
                (void)send_text_from_ws_task(Detail::build_tool_result_frame(frame.call_id, busy));
            }
            break;
        }

        case Detail::ServerFrameType::Speak: {
            SpeakCallback cb;
            {
                MutexGuard lock{state_mutex.get()};
                cb = speak_callback;
            }
            if (cb && !frame.text.empty()) {
                cb(frame.text);
            }
            break;
        }

        case Detail::ServerFrameType::Unknown:
            break;
        }
    }

    void handle_ws_data(const esp_websocket_event_data_t *data)
    {
        if (!data || data->data_len < 0) {
            return;
        }

        const uint8_t opcode = data->op_code & 0x0F;
        if (opcode >= WS_OPCODE_CONTROL_MIN) {
            // Control frames (ping/pong/close) may be interleaved with fragmented data frames
            return;
        }

        if (opcode == WS_OPCODE_TEXT) {
            if (data->payload_offset == 0) {
                rx_buf.clear();
                rx_in_text_frame = true;
                rx_overflow = false;
                if (data->payload_len < 0 ||
                    static_cast<size_t>(data->payload_len) > config.max_frame_size) {
                    ESP_LOGW(TAG, "Incoming WS frame too large (%d bytes), dropping",
                             data->payload_len);
                    rx_overflow = true;
                    return;
                }
                rx_buf.reserve(static_cast<size_t>(data->payload_len));
            }
        } else if (opcode == WS_OPCODE_CONT) {
            if (!rx_in_text_frame) {
                return;
            }
        } else {
            // Non-text data frame (e.g. binary): abort any in-progress text assembly
            rx_buf.clear();
            rx_in_text_frame = false;
            rx_overflow = false;
            return;
        }

        if (rx_overflow) {
            if (data->payload_offset + data->data_len >= data->payload_len && data->fin) {
                rx_in_text_frame = false;
                rx_overflow = false;
                rx_buf.clear();
            }
            return;
        }

        if (data->data_len > 0) {
            if (!data->data_ptr) {
                return;
            }
            if (rx_buf.size() + static_cast<size_t>(data->data_len) > config.max_frame_size) {
                ESP_LOGW(TAG, "WS frame exceeded max_frame_size (%u), dropping",
                         static_cast<unsigned>(config.max_frame_size));
                rx_buf.clear();
                rx_overflow = true;
                return;
            }
            rx_buf.append(data->data_ptr, static_cast<size_t>(data->data_len));
        }

        if (data->payload_offset + data->data_len >= data->payload_len && data->fin) {
            rx_in_text_frame = false;
            if (!rx_buf.empty()) {
                if (auto parsed = Detail::parse_server_frame(rx_buf); parsed) {
                    handle_parsed_frame(std::move(*parsed));
                } else {
                    ESP_LOGW(TAG, "Failed to parse WS JSON frame (%u bytes)",
                             static_cast<unsigned>(rx_buf.size()));
                }
            }
            rx_buf.clear();
        }
    }

    static void ws_event_handler(void *handler_args,
                                 [[maybe_unused]] esp_event_base_t base,
                                 int32_t event_id,
                                 void *event_data)
    {
        auto *self = static_cast<Impl *>(handler_args);
        if (!self) {
            return;
        }

        switch (event_id) {
        case WEBSOCKET_EVENT_CONNECTED:
            self->authenticated.store(false, std::memory_order_release);
            (void)xSemaphoreTake(self->auth_sem.get(), 0);
            ESP_LOGI(TAG, "WebSocket connected to %s", self->config.ws_url.c_str());
            // Send auth frame strictly before advertising connected state
            self->send_auth_frame();
            self->connected.store(true, std::memory_order_release);
            break;

        case WEBSOCKET_EVENT_DISCONNECTED:
            self->handle_disconnect_locked("websocket disconnected");
            break;

        case WEBSOCKET_EVENT_CLOSED:
            self->handle_disconnect_locked("websocket closed by peer");
            break;

        case WEBSOCKET_EVENT_FINISH:
            self->handle_disconnect_locked("websocket client stopped");
            break;

        case WEBSOCKET_EVENT_ERROR:
            ESP_LOGE(TAG, "WebSocket transport error");
            self->push_turn_event(OwnedStreamEvent{
                .type = StreamEventType::Error,
                .text = "websocket transport error",
                .tool = {},
            });
            break;

        case WEBSOCKET_EVENT_DATA:
            self->handle_ws_data(static_cast<const esp_websocket_event_data_t *>(event_data));
            break;

        default:
            break;
        }
    }

    static void tool_worker_entry(void *arg)
    {
        auto *self = static_cast<Impl *>(arg);
        self->tool_worker_loop();
        xSemaphoreGive(self->tool_worker_done.get());
        vTaskDelete(nullptr);
    }

    void tool_worker_loop()
    {
        while (running.load(std::memory_order_acquire)) {
            std::optional<PendingToolCall> call;
            {
                MutexGuard lock{tool_mutex.get()};
                if (!tool_queue.empty()) {
                    call.emplace(std::move(tool_queue.front()));
                    tool_queue.pop_front();
                }
            }
            if (!call) {
                (void)xSemaphoreTake(tool_notify.get(), pdMS_TO_TICKS(100));
                continue;
            }

            ToolHandler handler;
            {
                MutexGuard lock{tool_mutex.get()};
                if (const auto it = tools.find(call->name); it != tools.end()) {
                    handler = it->second;
                }
            }

            ToolResult result{};
            if (!handler) {
                result.ok = false;
                result.result_json = "{}";
                result.error = "unsupported_tool: " + call->name;
                ESP_LOGW(TAG, "Received unsupported tool_call '%s'", call->name.c_str());
            } else {
                ESP_LOGI(TAG, "Executing tool '%s' (call_id=%s)",
                         call->name.c_str(), call->call_id.c_str());
                result = handler(call->args_json);
            }

            if (!running.load(std::memory_order_acquire)) {
                break;
            }
            const std::string reply = Detail::build_tool_result_frame(call->call_id, result);
            if (!send_text_frame(reply)) {
                ESP_LOGE(TAG, "Failed to send tool_result for call_id=%s",
                         call->call_id.c_str());
            }
        }
    }

    [[nodiscard]] esp_err_t start()
    {
        if (running.load(std::memory_order_acquire)) {
            return ESP_ERR_INVALID_STATE;
        }
        if (config.ws_url.empty()) {
            ESP_LOGE(TAG, "AstrBot ws_url is empty");
            return ESP_ERR_INVALID_ARG;
        }
        if (!sync_primitives_ready()) {
            return ESP_ERR_NO_MEM;
        }

        (void)xSemaphoreTake(auth_sem.get(), 0);
        (void)xSemaphoreTake(turn_notify.get(), 0);
        (void)xSemaphoreTake(tool_notify.get(), 0);
        (void)xSemaphoreTake(tool_worker_done.get(), 0);
        running.store(true, std::memory_order_release);

        if (xTaskCreate(tool_worker_entry,
                        "astrbot_tools",
                        TOOL_WORKER_STACK_SIZE,
                        this,
                        TOOL_WORKER_PRIORITY,
                        &tool_worker_task) != pdPASS) {
            running.store(false, std::memory_order_release);
            return ESP_ERR_NO_MEM;
        }

        esp_websocket_client_config_t ws_cfg{};
        ws_cfg.uri = config.ws_url.c_str();
        ws_cfg.buffer_size = config.ws_buffer_size > 0 ? config.ws_buffer_size : DEFAULT_WS_BUFFER_SIZE;
        ws_cfg.task_stack = config.ws_task_stack > 0 ? config.ws_task_stack : DEFAULT_WS_TASK_STACK;
        ws_cfg.reconnect_timeout_ms = config.reconnect_timeout_ms;
        ws_cfg.network_timeout_ms = config.timeout_ms;
        ws_cfg.ping_interval_sec = config.ping_interval_sec;
        ws_cfg.disable_auto_reconnect = false;
        ws_cfg.enable_close_reconnect = true;

        if (is_wss_url(config.ws_url)) {
            if (config.ca_cert_pem && !config.ca_cert_pem->empty()) {
                ws_cfg.cert_pem = config.ca_cert_pem->c_str();
            } else {
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
                ws_cfg.crt_bundle_attach = esp_crt_bundle_attach;
#else
                ESP_LOGW(TAG, "WSS requested without ca_cert_pem and CONFIG_MBEDTLS_CERTIFICATE_BUNDLE disabled");
#endif
            }
        }

        {
            MutexGuard lock{send_mutex.get()};
            ws = esp_websocket_client_init(&ws_cfg);
        }
        if (!ws) {
            stop();
            return ESP_ERR_NO_MEM;
        }

        if (const auto err = esp_websocket_register_events(
                ws, WEBSOCKET_EVENT_ANY, ws_event_handler, this);
            err != ESP_OK) {
            stop();
            return err;
        }

        if (const auto err = esp_websocket_client_start(ws); err != ESP_OK) {
            stop();
            return err;
        }

        return ESP_OK;
    }

    void stop() noexcept
    {
        const bool was_running = running.exchange(false, std::memory_order_acq_rel);
        connected.store(false, std::memory_order_release);
        authenticated.store(false, std::memory_order_release);

        // Wake any blocked chat_stream() or tool_worker_loop() first
        if (auth_sem) {
            xSemaphoreGive(auth_sem.get());
        }
        if (turn_notify) {
            xSemaphoreGive(turn_notify.get());
        }
        if (tool_notify) {
            xSemaphoreGive(tool_notify.get());
        }

        // Wait for any active chat_stream() call to exit cleanly
        if (chat_mutex) {
            MutexGuard chat_lock{chat_mutex.get()};
        }

        // Wait for tool worker to exit before destroying the WS handle
        if (was_running && tool_worker_task && tool_worker_done) {
            (void)xSemaphoreTake(tool_worker_done.get(), portMAX_DELAY);
            tool_worker_task = nullptr;
        }

        if (send_mutex) {
            MutexGuard lock{send_mutex.get()};
            if (ws) {
                (void)esp_websocket_client_stop(ws);
                (void)esp_websocket_client_destroy(ws);
                ws = nullptr;
            }
        }

        if (tool_mutex) {
            MutexGuard lock{tool_mutex.get()};
            tool_queue.clear();
        }
        if (turn_mutex) {
            MutexGuard lock{turn_mutex.get()};
            active_turn_id.clear();
            turn_queue.clear();
        }
        rx_buf.clear();
        rx_in_text_frame = false;
        rx_overflow = false;
    }

    [[nodiscard]] esp_err_t chat_stream(std::string_view user_text,
                                        const StreamCallback &on_event)
    {
        if (!running.load(std::memory_order_acquire) || !on_event || !sync_primitives_ready()) {
            return ESP_ERR_INVALID_STATE;
        }

        MutexGuard chat_lock{chat_mutex.get()};
        if (!running.load(std::memory_order_acquire)) {
            return ESP_ERR_INVALID_STATE;
        }

        if (!authenticated.load(std::memory_order_acquire)) {
            (void)xSemaphoreTake(auth_sem.get(), pdMS_TO_TICKS(AUTH_WAIT_MS));
            if (!running.load(std::memory_order_acquire)) {
                return ESP_ERR_INVALID_STATE;
            }
            if (!authenticated.load(std::memory_order_acquire)) {
                const StreamEvent err_ev{
                    .type = StreamEventType::Error,
                    .text = "AstrBot not connected or not authenticated",
                    .tool = {},
                };
                (void)on_event(err_ev);
                return ESP_ERR_INVALID_STATE;
            }
        }

        const uint32_t seq = turn_seq.fetch_add(1, std::memory_order_relaxed) + 1;
        std::array<char, 32> turn_buf{};
        std::snprintf(turn_buf.data(),
                      turn_buf.size(),
                      "t_%lld_%lu",
                      static_cast<long long>(now_ms()),
                      static_cast<unsigned long>(seq));
        const std::string turn_id{turn_buf.data()};

        {
            MutexGuard lock{turn_mutex.get()};
            active_turn_id = turn_id;
            turn_queue.clear();
        }
        (void)xSemaphoreTake(turn_notify.get(), 0);

        struct ActiveTurnReset {
            Impl *self;
            ~ActiveTurnReset()
            {
                MutexGuard lock{self->turn_mutex.get()};
                self->active_turn_id.clear();
                self->turn_queue.clear();
            }
        } guard{this};

        const std::string chat_frame = Detail::build_chat_frame(turn_id, user_text);
        if (!send_text_frame(chat_frame)) {
            const StreamEvent err_ev{
                .type = StreamEventType::Error,
                .text = "failed to send chat frame",
                .tool = {},
            };
            (void)on_event(err_ev);
            return ESP_FAIL;
        }

        int64_t deadline_ms = now_ms() + config.timeout_ms;

        while (running.load(std::memory_order_acquire)) {
            std::optional<OwnedStreamEvent> ev;
            {
                MutexGuard lock{turn_mutex.get()};
                if (!turn_queue.empty()) {
                    ev.emplace(std::move(turn_queue.front()));
                    turn_queue.pop_front();
                }
            }

            if (!ev) {
                const int64_t rem_ms = deadline_ms - now_ms();
                if (rem_ms <= 0) {
                    const std::string cancel_frame = Detail::build_cancel_frame(turn_id);
                    (void)send_text_frame(cancel_frame);
                    const StreamEvent err_ev{
                        .type = StreamEventType::Error,
                        .text = "AstrBot response timeout",
                        .tool = {},
                    };
                    (void)on_event(err_ev);
                    return ESP_ERR_TIMEOUT;
                }
                const int64_t wait_ms = rem_ms < 200 ? rem_ms : 200;
                (void)xSemaphoreTake(turn_notify.get(), pdMS_TO_TICKS(wait_ms));
                continue;
            }

            if (ev->type == StreamEventType::Delta || ev->type == StreamEventType::Status) {
                deadline_ms = now_ms() + config.timeout_ms;
            }

            const StreamEvent view{
                .type = ev->type,
                .text = ev->text,
                .tool = ev->tool,
            };
            const bool keep_going = on_event(view);

            if (ev->type == StreamEventType::Done) {
                return ESP_OK;
            }
            if (ev->type == StreamEventType::Error) {
                return ESP_FAIL;
            }
            if (!keep_going) {
                const std::string cancel_frame = Detail::build_cancel_frame(turn_id);
                (void)send_text_frame(cancel_frame);
                return ESP_OK;
            }
        }

        return ESP_ERR_INVALID_STATE;
    }
};

Client::Client(Config config) : impl_(std::make_unique<Impl>(std::move(config))) {}

Client::~Client() = default;

Client::Client(Client &&other) noexcept = default;
Client &Client::operator=(Client &&other) noexcept = default;

void Client::register_tool(std::string name, ToolHandler handler)
{
    if (!impl_ || name.empty() || !handler) {
        return;
    }
    MutexGuard lock{impl_->tool_mutex.get()};
    impl_->tools[std::move(name)] = std::move(handler);
}

void Client::set_speak_callback(SpeakCallback callback)
{
    if (!impl_) {
        return;
    }
    MutexGuard lock{impl_->state_mutex.get()};
    impl_->speak_callback = std::move(callback);
}

esp_err_t Client::start()
{
    return impl_ ? impl_->start() : ESP_ERR_INVALID_STATE;
}

void Client::stop() noexcept
{
    if (impl_) {
        impl_->stop();
    }
}

bool Client::is_connected() const noexcept
{
    return impl_ && impl_->connected.load(std::memory_order_acquire);
}

bool Client::is_authenticated() const noexcept
{
    return impl_ && impl_->authenticated.load(std::memory_order_acquire);
}

esp_err_t Client::chat_stream(std::string_view user_text, const StreamCallback &on_event)
{
    return impl_ ? impl_->chat_stream(user_text, on_event) : ESP_ERR_INVALID_STATE;
}

} // namespace AstrBot
