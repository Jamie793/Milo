#include "astrbot.hpp"
#include "astrbot_internal.hpp"

#include <atomic>
#include <cstdio>
#include <deque>
#include <map>
#include <utility>
#include <vector>

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace AstrBot {

namespace {

constexpr const char *TAG = "astrbot";
constexpr uint8_t WS_OPCODE_CONT = 0x00;
constexpr uint8_t WS_OPCODE_TEXT = 0x01;
constexpr int WS_SEND_TIMEOUT_MS = 5000;
constexpr int AUTH_WAIT_MS = 3000;
constexpr uint32_t TOOL_WORKER_STACK_SIZE = 6144;
constexpr UBaseType_t TOOL_WORKER_PRIORITY = 5;

[[nodiscard]] int64_t now_ms() noexcept
{
    return esp_timer_get_time() / 1000;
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

    SemaphoreHandle_t state_mutex = nullptr;
    SemaphoreHandle_t send_mutex = nullptr;
    SemaphoreHandle_t auth_sem = nullptr;

    // Active turn event queue
    SemaphoreHandle_t turn_mutex = nullptr;
    SemaphoreHandle_t turn_notify = nullptr;
    std::string active_turn_id;
    std::deque<OwnedStreamEvent> turn_queue;

    // Tool worker queue & registry
    SemaphoreHandle_t tool_mutex = nullptr;
    SemaphoreHandle_t tool_notify = nullptr;
    SemaphoreHandle_t tool_worker_done = nullptr;
    TaskHandle_t tool_worker_task = nullptr;
    std::map<std::string, ToolHandler> tools;
    std::deque<PendingToolCall> tool_queue;

    SpeakCallback speak_callback;

    // Fragment reassembly buffer (only accessed on WS event callback task)
    std::string rx_buf;
    bool rx_in_text_frame = false;
    bool rx_overflow = false;

    explicit Impl(Config cfg) : config(std::move(cfg)) {}

    ~Impl() { stop(); }

    [[nodiscard]] bool init_sync_primitives()
    {
        state_mutex = xSemaphoreCreateMutex();
        send_mutex = xSemaphoreCreateMutex();
        auth_sem = xSemaphoreCreateBinary();
        turn_mutex = xSemaphoreCreateMutex();
        turn_notify = xSemaphoreCreateBinary();
        tool_mutex = xSemaphoreCreateMutex();
        tool_notify = xSemaphoreCreateBinary();
        tool_worker_done = xSemaphoreCreateBinary();
        return state_mutex && send_mutex && auth_sem && turn_mutex && turn_notify &&
               tool_mutex && tool_notify && tool_worker_done;
    }

    void destroy_sync_primitives() noexcept
    {
        const auto del = [](SemaphoreHandle_t &sem) noexcept {
            if (sem) {
                vSemaphoreDelete(sem);
                sem = nullptr;
            }
        };
        del(state_mutex);
        del(send_mutex);
        del(auth_sem);
        del(turn_mutex);
        del(turn_notify);
        del(tool_mutex);
        del(tool_notify);
        del(tool_worker_done);
    }

    [[nodiscard]] bool send_text_frame(std::string_view payload)
    {
        if (!ws || payload.empty() || !connected.load(std::memory_order_acquire)) {
            return false;
        }
        MutexGuard lock{send_mutex};
        if (!ws || !connected.load(std::memory_order_acquire)) {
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
            MutexGuard lock{turn_mutex};
            if (active_turn_id.empty()) {
                return;
            }
            turn_queue.push_back(std::move(ev));
        }
        xSemaphoreGive(turn_notify);
    }

    void send_auth_frame()
    {
        std::vector<std::string> caps;
        {
            MutexGuard lock{tool_mutex};
            caps.reserve(tools.size());
            for (const auto &[name, _] : tools) {
                caps.push_back(name);
            }
        }
        const std::string frame =
            Detail::build_auth_frame(config.device_id, config.token, caps);
        if (!send_text_frame(frame)) {
            ESP_LOGW(TAG, "Failed to send auth frame");
        }
    }

    void handle_parsed_frame(Detail::ServerFrame frame)
    {
        switch (frame.type) {
        case Detail::ServerFrameType::AuthOk:
            authenticated.store(true, std::memory_order_release);
            xSemaphoreGive(auth_sem);
            ESP_LOGI(TAG, "Authenticated with AstrBot as '%s'", config.device_id.c_str());
            break;

        case Detail::ServerFrameType::AuthError:
            authenticated.store(false, std::memory_order_release);
            xSemaphoreGive(auth_sem);
            ESP_LOGE(TAG, "AstrBot auth rejected: %s", frame.message.c_str());
            break;

        case Detail::ServerFrameType::Delta: {
            MutexGuard lock{turn_mutex};
            if (!active_turn_id.empty() &&
                (frame.turn_id.empty() || frame.turn_id == active_turn_id)) {
                turn_queue.push_back(OwnedStreamEvent{
                    .type = StreamEventType::Delta,
                    .text = std::move(frame.text),
                    .tool = {},
                });
                xSemaphoreGive(turn_notify);
            }
            break;
        }

        case Detail::ServerFrameType::Status: {
            MutexGuard lock{turn_mutex};
            if (!active_turn_id.empty() &&
                (frame.turn_id.empty() || frame.turn_id == active_turn_id)) {
                turn_queue.push_back(OwnedStreamEvent{
                    .type = StreamEventType::Status,
                    .text = std::move(frame.state),
                    .tool = std::move(frame.tool),
                });
                xSemaphoreGive(turn_notify);
            }
            break;
        }

        case Detail::ServerFrameType::Done: {
            MutexGuard lock{turn_mutex};
            if (!active_turn_id.empty() &&
                (frame.turn_id.empty() || frame.turn_id == active_turn_id)) {
                turn_queue.push_back(OwnedStreamEvent{
                    .type = StreamEventType::Done,
                    .text = {},
                    .tool = {},
                });
                xSemaphoreGive(turn_notify);
            }
            break;
        }

        case Detail::ServerFrameType::Error: {
            MutexGuard lock{turn_mutex};
            if (!active_turn_id.empty() &&
                (frame.turn_id.empty() || frame.turn_id == active_turn_id)) {
                turn_queue.push_back(OwnedStreamEvent{
                    .type = StreamEventType::Error,
                    .text = std::move(frame.message),
                    .tool = {},
                });
                xSemaphoreGive(turn_notify);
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
            {
                MutexGuard lock{tool_mutex};
                tool_queue.push_back(PendingToolCall{
                    .call_id = std::move(frame.call_id),
                    .name = std::move(frame.tool),
                    .args_json = std::move(frame.args_json),
                });
            }
            xSemaphoreGive(tool_notify);
            break;
        }

        case Detail::ServerFrameType::Speak: {
            SpeakCallback cb;
            {
                MutexGuard lock{state_mutex};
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
        if (!data || !data->data_ptr || data->data_len <= 0) {
            return;
        }

        const uint8_t opcode = data->op_code & 0x0F;
        if (opcode == WS_OPCODE_TEXT) {
            if (data->payload_offset == 0) {
                rx_buf.clear();
                rx_in_text_frame = true;
                rx_overflow = false;
                if (static_cast<size_t>(data->payload_len) > config.max_frame_size) {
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
            return;
        }

        if (rx_overflow) {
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

        if (data->payload_offset + data->data_len >= data->payload_len && data->fin) {
            rx_in_text_frame = false;
            if (auto parsed = Detail::parse_server_frame(rx_buf); parsed) {
                handle_parsed_frame(std::move(*parsed));
            } else {
                ESP_LOGW(TAG, "Failed to parse WS JSON frame (%u bytes)",
                         static_cast<unsigned>(rx_buf.size()));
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
            self->connected.store(true, std::memory_order_release);
            self->authenticated.store(false, std::memory_order_release);
            ESP_LOGI(TAG, "WebSocket connected to %s", self->config.ws_url.c_str());
            self->send_auth_frame();
            break;

        case WEBSOCKET_EVENT_DISCONNECTED:
            self->connected.store(false, std::memory_order_release);
            self->authenticated.store(false, std::memory_order_release);
            self->rx_buf.clear();
            self->rx_in_text_frame = false;
            ESP_LOGW(TAG, "WebSocket disconnected");
            self->push_turn_event(OwnedStreamEvent{
                .type = StreamEventType::Error,
                .text = "websocket disconnected",
                .tool = {},
            });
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
        xSemaphoreGive(self->tool_worker_done);
        vTaskDelete(nullptr);
    }

    void tool_worker_loop()
    {
        while (running.load(std::memory_order_acquire)) {
            PendingToolCall call{};
            bool has_call = false;
            {
                MutexGuard lock{tool_mutex};
                if (!tool_queue.empty()) {
                    call = std::move(tool_queue.front());
                    tool_queue.pop_front();
                    has_call = true;
                }
            }
            if (!has_call) {
                (void)xSemaphoreTake(tool_notify, pdMS_TO_TICKS(100));
                continue;
            }

            ToolHandler handler;
            {
                MutexGuard lock{tool_mutex};
                if (const auto it = tools.find(call.name); it != tools.end()) {
                    handler = it->second;
                }
            }

            ToolResult result{};
            if (!handler) {
                result.ok = false;
                result.result_json = "{}";
                result.error = "unsupported_tool: " + call.name;
                ESP_LOGW(TAG, "Received unsupported tool_call '%s'", call.name.c_str());
            } else {
                ESP_LOGI(TAG, "Executing tool '%s' (call_id=%s)",
                         call.name.c_str(), call.call_id.c_str());
                result = handler(call.args_json);
            }

            const std::string reply = Detail::build_tool_result_frame(call.call_id, result);
            if (!send_text_frame(reply)) {
                ESP_LOGE(TAG, "Failed to send tool_result for call_id=%s",
                         call.call_id.c_str());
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
        if (!init_sync_primitives()) {
            destroy_sync_primitives();
            return ESP_ERR_NO_MEM;
        }

        running.store(true, std::memory_order_release);

        if (xTaskCreate(tool_worker_entry,
                        "astrbot_tools",
                        TOOL_WORKER_STACK_SIZE,
                        this,
                        TOOL_WORKER_PRIORITY,
                        &tool_worker_task) != pdPASS) {
            running.store(false, std::memory_order_release);
            destroy_sync_primitives();
            return ESP_ERR_NO_MEM;
        }

        esp_websocket_client_config_t ws_cfg{};
        ws_cfg.uri = config.ws_url.c_str();
        ws_cfg.buffer_size = config.ws_buffer_size;
        ws_cfg.reconnect_timeout_ms = config.reconnect_timeout_ms;
        ws_cfg.network_timeout_ms = config.timeout_ms;
        ws_cfg.ping_interval_sec = config.ping_interval_sec;
        ws_cfg.disable_auto_reconnect = false;
        if (config.ca_cert_pem && !config.ca_cert_pem->empty()) {
            ws_cfg.cert_pem = config.ca_cert_pem->c_str();
        }

        ws = esp_websocket_client_init(&ws_cfg);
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

        if (ws) {
            (void)esp_websocket_client_stop(ws);
            (void)esp_websocket_client_destroy(ws);
            ws = nullptr;
        }

        connected.store(false, std::memory_order_release);
        authenticated.store(false, std::memory_order_release);

        if (was_running && tool_worker_task) {
            xSemaphoreGive(tool_notify);
            (void)xSemaphoreTake(tool_worker_done, pdMS_TO_TICKS(3000));
            tool_worker_task = nullptr;
        }

        destroy_sync_primitives();
        rx_buf.clear();
    }

    [[nodiscard]] esp_err_t chat_stream(std::string_view user_text,
                                        const StreamCallback &on_event)
    {
        if (!running.load(std::memory_order_acquire) || !on_event) {
            return ESP_ERR_INVALID_STATE;
        }

        if (!authenticated.load(std::memory_order_acquire)) {
            (void)xSemaphoreTake(auth_sem, pdMS_TO_TICKS(AUTH_WAIT_MS));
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
        char turn_buf[32]{};
        std::snprintf(turn_buf,
                      sizeof(turn_buf),
                      "t_%lld_%lu",
                      static_cast<long long>(now_ms()),
                      static_cast<unsigned long>(seq));
        const std::string turn_id{turn_buf};

        {
            MutexGuard lock{turn_mutex};
            active_turn_id = turn_id;
            turn_queue.clear();
        }
        (void)xSemaphoreTake(turn_notify, 0);

        struct ActiveTurnReset {
            Impl *self;
            ~ActiveTurnReset()
            {
                MutexGuard lock{self->turn_mutex};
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
            OwnedStreamEvent ev{};
            bool has_ev = false;
            {
                MutexGuard lock{turn_mutex};
                if (!turn_queue.empty()) {
                    ev = std::move(turn_queue.front());
                    turn_queue.pop_front();
                    has_ev = true;
                }
            }

            if (!has_ev) {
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
                (void)xSemaphoreTake(turn_notify, pdMS_TO_TICKS(wait_ms));
                continue;
            }

            if (ev.type == StreamEventType::Delta || ev.type == StreamEventType::Status) {
                deadline_ms = now_ms() + config.timeout_ms;
            }

            const StreamEvent view{
                .type = ev.type,
                .text = ev.text,
                .tool = ev.tool,
            };
            const bool keep_going = on_event(view);

            if (ev.type == StreamEventType::Done) {
                return ESP_OK;
            }
            if (ev.type == StreamEventType::Error) {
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
    if (impl_->tool_mutex) {
        MutexGuard lock{impl_->tool_mutex};
        impl_->tools[std::move(name)] = std::move(handler);
    } else {
        impl_->tools[std::move(name)] = std::move(handler);
    }
}

void Client::set_speak_callback(SpeakCallback callback)
{
    if (!impl_) {
        return;
    }
    if (impl_->state_mutex) {
        MutexGuard lock{impl_->state_mutex};
        impl_->speak_callback = std::move(callback);
    } else {
        impl_->speak_callback = std::move(callback);
    }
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
