#include "llm.hpp"
#include "llm_internal.hpp"

#include <algorithm>
#include <cctype>
#include <memory>
#include <ranges>

#include "sdkconfig.h"
#include "esp_http_client.h"
#include "esp_log.h"
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif

namespace LLM {

namespace {

constexpr const char *TAG = "llm";
constexpr size_t ERR_BODY_MAX_SIZE = 4096;
constexpr int KEEP_ALIVE_IDLE_SEC = 15;
constexpr int KEEP_ALIVE_INTERVAL_SEC = 5;
constexpr int KEEP_ALIVE_COUNT = 3;

struct HttpClientDeleter {
    void operator()(esp_http_client_handle_t h) const noexcept
    {
        if (h) {
            esp_http_client_cleanup(h);
        }
    }
};
using HttpClientPtr = std::unique_ptr<esp_http_client, HttpClientDeleter>;

[[nodiscard]] bool is_https_url(std::string_view url) noexcept
{
    constexpr std::string_view HTTPS_PREFIX = "https://";
    if (url.size() < HTTPS_PREFIX.size()) {
        return false;
    }
    return std::ranges::equal(
        url.substr(0, HTTPS_PREFIX.size()),
        HTTPS_PREFIX,
        [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) == b;
        });
}

struct HttpContext {
    bool is_stream = false;
    int http_status = 0;
    bool status_captured = false;
    bool callback_invoked = false;

    std::optional<Detail::SseParser> sse;

    std::string body_buf;
    size_t body_max = ERR_BODY_MAX_SIZE;
    bool body_truncated = false;
};

} // namespace

namespace Detail {

struct HttpSession {
    HttpClientPtr http;
    HttpContext *active_ctx = nullptr;

    std::string url;
    int timeout_ms = 0;
    int rx_buffer_size = 0;
    int tx_buffer_size = 0;
    bool skip_cert_common_name_check = false;
    std::string cert_pem;
    bool has_live_conn = false;

    void close_transport() noexcept
    {
        if (http) {
            esp_http_client_close(http.get());
        }
        has_live_conn = false;
    }

    void reset() noexcept
    {
        active_ctx = nullptr;
        http.reset();
        url.clear();
        has_live_conn = false;
    }
};

} // namespace Detail

namespace {

class ActiveContextGuard {
public:
    ActiveContextGuard(Detail::HttpSession &session, HttpContext &ctx) noexcept
        : session_(session)
    {
        session_.active_ctx = &ctx;
    }

    ~ActiveContextGuard()
    {
        session_.active_ctx = nullptr;
        if (session_.http) {
            (void)esp_http_client_set_post_field(session_.http.get(), nullptr, 0);
        }
    }

    ActiveContextGuard(const ActiveContextGuard &) = delete;
    ActiveContextGuard &operator=(const ActiveContextGuard &) = delete;

private:
    Detail::HttpSession &session_;
};

esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    auto *session = static_cast<Detail::HttpSession *>(evt->user_data);
    if (!session || !session->active_ctx) {
        return ESP_OK;
    }
    auto *ctx = session->active_ctx;

    switch (evt->event_id) {
    case HTTP_EVENT_ON_DATA:
        if (!ctx->status_captured) {
            ctx->http_status = esp_http_client_get_status_code(evt->client);
            ctx->status_captured = true;
            if (ctx->is_stream && ctx->sse) {
                ctx->sse->set_http_status(ctx->http_status);
            }
        }

        if (evt->data && evt->data_len > 0) {
            const bool is_2xx = (ctx->http_status >= 200 && ctx->http_status < 300);
            const std::string_view chunk{static_cast<const char *>(evt->data),
                                         static_cast<size_t>(evt->data_len)};
            if (ctx->is_stream && is_2xx && ctx->sse) {
                ctx->callback_invoked = true;
                if (!ctx->sse->feed(chunk)) {
                    // Close transport immediately to stop esp_http_client_perform early
                    esp_http_client_close(evt->client);
                    return ESP_FAIL;
                }
            } else if (ctx->body_buf.size() >= ctx->body_max) {
                ctx->body_truncated = true;
            } else {
                const size_t avail = ctx->body_max - ctx->body_buf.size();
                const size_t to_copy = std::min(chunk.size(), avail);
                if (to_copy < chunk.size()) {
                    ctx->body_truncated = true;
                }
                ctx->body_buf.append(chunk.data(), to_copy);
            }
        }
        break;

    case HTTP_EVENT_ON_FINISH:
        if (!ctx->status_captured) {
            ctx->http_status = esp_http_client_get_status_code(evt->client);
            ctx->status_captured = true;
            if (ctx->is_stream && ctx->sse) {
                ctx->sse->set_http_status(ctx->http_status);
            }
        }
        break;

    default:
        break;
    }

    return ESP_OK;
}

[[nodiscard]] esp_err_t ensure_http_session(const Config &cfg,
                                            const std::string &url,
                                            std::unique_ptr<Detail::HttpSession> &session)
{
    const int timeout_ms = (cfg.timeout_ms > 0) ? cfg.timeout_ms : DEFAULT_TIMEOUT_MS;
    const int rx_buf = (cfg.rx_buffer_size > 0) ? cfg.rx_buffer_size : DEFAULT_RX_BUFFER_SIZE;
    const int tx_buf = (cfg.tx_buffer_size > 0) ? cfg.tx_buffer_size : DEFAULT_TX_BUFFER_SIZE;

    if (!session) {
        session = std::make_unique<Detail::HttpSession>();
    }

    const bool config_matches =
        session->http &&
        session->url == url &&
        session->timeout_ms == timeout_ms &&
        session->rx_buffer_size == rx_buf &&
        session->tx_buffer_size == tx_buf &&
        session->skip_cert_common_name_check == cfg.skip_cert_common_name_check &&
        session->cert_pem == cfg.cert_pem;

    if (config_matches) {
        return ESP_OK;
    }

    session->reset();

    esp_http_client_config_t http_cfg{};
    http_cfg.url = url.c_str();
    http_cfg.method = HTTP_METHOD_POST;
    http_cfg.timeout_ms = timeout_ms;
    http_cfg.buffer_size = rx_buf;
    http_cfg.buffer_size_tx = tx_buf;
    http_cfg.event_handler = http_event_handler;
    http_cfg.user_data = session.get();
    http_cfg.skip_cert_common_name_check = cfg.skip_cert_common_name_check;
    http_cfg.keep_alive_enable = true;
    http_cfg.keep_alive_idle = KEEP_ALIVE_IDLE_SEC;
    http_cfg.keep_alive_interval = KEEP_ALIVE_INTERVAL_SEC;
    http_cfg.keep_alive_count = KEEP_ALIVE_COUNT;

    if (is_https_url(url)) {
        if (!cfg.cert_pem.empty()) {
            http_cfg.cert_pem = cfg.cert_pem.c_str();
        } else {
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
            http_cfg.crt_bundle_attach = esp_crt_bundle_attach;
#else
            ESP_LOGW(TAG, "HTTPS requested without cert_pem and CONFIG_MBEDTLS_CERTIFICATE_BUNDLE disabled");
#endif
        }
    }

    HttpClientPtr http{esp_http_client_init(&http_cfg)};
    if (!http) {
        ESP_LOGE(TAG, "Failed to initialize esp_http_client");
        return ESP_ERR_NO_MEM;
    }

    session->http = std::move(http);
    session->url = url;
    session->timeout_ms = timeout_ms;
    session->rx_buffer_size = rx_buf;
    session->tx_buffer_size = tx_buf;
    session->skip_cert_common_name_check = cfg.skip_cert_common_name_check;
    session->cert_pem = cfg.cert_pem;
    session->has_live_conn = false;
    return ESP_OK;
}

[[nodiscard]] esp_err_t prepare_http_request(const Config &cfg,
                                             Detail::HttpSession &session,
                                             const std::string &payload,
                                             bool is_stream)
{
    esp_http_client_handle_t http = session.http.get();

    if (const auto err = esp_http_client_set_method(http, HTTP_METHOD_POST); err != ESP_OK) {
        return err;
    }
    if (const auto err = esp_http_client_set_header(http, "Connection", "keep-alive");
        err != ESP_OK) {
        return err;
    }
    if (const auto err = esp_http_client_set_header(http, "Content-Type", "application/json");
        err != ESP_OK) {
        return err;
    }

    if (is_stream) {
        if (const auto err = esp_http_client_set_header(http, "Accept", "text/event-stream");
            err != ESP_OK) {
            return err;
        }
        if (const auto err = esp_http_client_set_header(http, "Cache-Control", "no-cache");
            err != ESP_OK) {
            return err;
        }
    } else {
        if (const auto err = esp_http_client_set_header(http, "Accept", "application/json");
            err != ESP_OK) {
            return err;
        }
        (void)esp_http_client_delete_header(http, "Cache-Control");
    }

    if (!cfg.api_key.empty()) {
        const std::string auth = "Bearer " + cfg.api_key;
        if (const auto err = esp_http_client_set_header(http, "Authorization", auth.c_str());
            err != ESP_OK) {
            return err;
        }
    } else {
        (void)esp_http_client_delete_header(http, "Authorization");
    }

    for (const auto &[key, value] : cfg.extra_headers) {
        if (key.empty()) {
            return ESP_ERR_INVALID_ARG;
        }
        if (const auto err = esp_http_client_set_header(http, key.c_str(), value.c_str());
            err != ESP_OK) {
            return err;
        }
    }

    if (const auto err = esp_http_client_set_post_field(
            http, payload.c_str(), static_cast<int>(payload.size()));
        err != ESP_OK) {
        return err;
    }

    return ESP_OK;
}

[[nodiscard]] esp_err_t perform_with_keepalive_retry(Detail::HttpSession &session,
                                                     HttpContext &ctx)
{
    const bool reused = session.has_live_conn;
    esp_err_t err = esp_http_client_perform(session.http.get());
    if (err != ESP_OK && err != ESP_ERR_HTTP_EAGAIN && err != ESP_ERR_TIMEOUT &&
        reused && !ctx.status_captured && !ctx.callback_invoked) {
        ESP_LOGW(TAG, "Keep-alive connection closed by peer (%s), reconnecting...",
                 esp_err_to_name(err));
        session.close_transport();
        ctx.http_status = 0;
        ctx.status_captured = false;
        ctx.body_buf.clear();
        ctx.body_truncated = false;
        err = esp_http_client_perform(session.http.get());
    }
    return err;
}

} // namespace

Client::Client() = default;
Client::Client(Config config) : config_(std::move(config)) {}
Client::~Client() = default;
Client::Client(Client &&) noexcept = default;
Client &Client::operator=(Client &&) noexcept = default;

void Client::close_connection() noexcept
{
    if (session_) {
        session_->reset();
    }
}

void Client::set_config(Config config)
{
    config_ = std::move(config);
    close_connection();
}

void Client::set_base_url(std::string base_url)
{
    config_.base_url = std::move(base_url);
    close_connection();
}

void Client::set_api_key(std::string api_key) { config_.api_key = std::move(api_key); }

void Client::set_model(std::string model) { config_.model = std::move(model); }

void Client::set_default_params(Params params) { default_params_ = std::move(params); }

void Client::clear_default_params() noexcept { default_params_.reset(); }

esp_err_t Client::chat_stream(const ChatRequest &request, const StreamCallback &callback) const
{
    return chat_stream(request.messages, callback, request.params);
}

esp_err_t Client::chat_stream(std::span<const Message> messages,
                              const StreamCallback &callback,
                              const std::optional<Params> &params) const
{
    if (!callback || config_.base_url.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    const std::string url = Detail::build_endpoint_url(config_.base_url, config_.endpoint_path);
    if (url.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    std::string payload;
    if (const auto err = Detail::build_request_json(
            config_.model, default_params_, messages, params, true, payload);
        err != ESP_OK) {
        return err;
    }

    if (const auto err = ensure_http_session(config_, url, session_); err != ESP_OK) {
        return err;
    }
    if (const auto err = prepare_http_request(config_, *session_, payload, true); err != ESP_OK) {
        return err;
    }

    HttpContext ctx;
    ctx.is_stream = true;
    ctx.body_max = ERR_BODY_MAX_SIZE;
    ctx.sse.emplace(config_.max_sse_line_size, callback);

    ActiveContextGuard ctx_guard{*session_, ctx};
    const esp_err_t perform_err = perform_with_keepalive_retry(*session_, ctx);
    if (ctx.http_status == 0) {
        ctx.http_status = esp_http_client_get_status_code(session_->http.get());
        ctx.sse->set_http_status(ctx.http_status);
    }

    if (ctx.sse->aborted()) {
        session_->close_transport();
        ESP_LOGD(TAG, "Stream aborted by callback");
        return ESP_OK;
    }

    const bool peer_closed_after_complete =
        (perform_err == ESP_ERR_HTTP_CONNECTION_CLOSED) &&
        (ctx.http_status >= 200 && ctx.http_status < 300) &&
        (ctx.sse->done() || ctx.sse->has_finish_reason());

    if (perform_err != ESP_OK) {
        session_->close_transport();
    } else {
        session_->has_live_conn = true;
    }

    if (ctx.sse->has_error()) {
        return ESP_FAIL;
    }

    if (perform_err != ESP_OK && !peer_closed_after_complete) {
        const char *err_name = esp_err_to_name(perform_err);
        ESP_LOGE(TAG, "HTTP stream request failed: %s (status=%d)", err_name, ctx.http_status);
        callback(StreamEvent{
            .type = StreamEventType::Error,
            .delta = err_name,
            .finish_reason = {},
            .usage = ctx.sse->usage(),
            .has_usage = ctx.sse->has_usage(),
            .http_status = ctx.http_status,
        });
        return perform_err;
    }

    if (ctx.http_status < 200 || ctx.http_status >= 300) {
        const std::string err_msg = Detail::extract_error_message(ctx.body_buf);
        ESP_LOGE(TAG, "LLM API HTTP %d: %s", ctx.http_status, err_msg.c_str());
        callback(StreamEvent{
            .type = StreamEventType::Error,
            .delta = err_msg,
            .finish_reason = {},
            .usage = ctx.sse->usage(),
            .has_usage = ctx.sse->has_usage(),
            .http_status = ctx.http_status,
        });
        return ESP_FAIL;
    }

    ctx.sse->finish();
    return ctx.sse->has_error() ? ESP_FAIL : ESP_OK;
}

esp_err_t Client::chat_stream_simple(std::string_view user_prompt,
                                     const StreamCallback &callback,
                                     std::string_view system_prompt,
                                     const std::optional<Params> &params) const
{
    if (user_prompt.empty() || !callback) {
        return ESP_ERR_INVALID_ARG;
    }

    std::vector<Message> messages;
    messages.reserve(system_prompt.empty() ? 1 : 2);
    if (!system_prompt.empty()) {
        messages.push_back(Message::system(system_prompt));
    }
    messages.push_back(Message::user(user_prompt));
    return chat_stream(messages, callback, params);
}

esp_err_t Client::chat(const ChatRequest &request, Response &out_response) const
{
    return chat(request.messages, out_response, request.params);
}

esp_err_t Client::chat(std::span<const Message> messages,
                       Response &out_response,
                       const std::optional<Params> &params) const
{
    out_response = Response{};
    if (config_.base_url.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    const std::string url = Detail::build_endpoint_url(config_.base_url, config_.endpoint_path);
    if (url.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    std::string payload;
    if (const auto err = Detail::build_request_json(
            config_.model, default_params_, messages, params, false, payload);
        err != ESP_OK) {
        return err;
    }

    if (const auto err = ensure_http_session(config_, url, session_); err != ESP_OK) {
        return err;
    }
    if (const auto err = prepare_http_request(config_, *session_, payload, false); err != ESP_OK) {
        return err;
    }

    HttpContext ctx;
    ctx.is_stream = false;
    ctx.body_max = (config_.max_response_size > 0) ? config_.max_response_size : DEFAULT_MAX_RESPONSE_SIZE;

    ActiveContextGuard ctx_guard{*session_, ctx};
    const esp_err_t perform_err = perform_with_keepalive_retry(*session_, ctx);
    if (ctx.http_status == 0) {
        ctx.http_status = esp_http_client_get_status_code(session_->http.get());
    }
    out_response.http_status = ctx.http_status;

    if (perform_err != ESP_OK) {
        session_->close_transport();
        const char *err_name = esp_err_to_name(perform_err);
        ESP_LOGE(TAG, "HTTP chat request failed: %s (status=%d)", err_name, ctx.http_status);
        out_response.error_message = err_name;
        return perform_err;
    }

    session_->has_live_conn = true;

    if (ctx.http_status < 200 || ctx.http_status >= 300) {
        out_response.error_message = Detail::extract_error_message(ctx.body_buf);
        ESP_LOGE(TAG, "LLM API HTTP %d: %s", ctx.http_status, out_response.error_message.c_str());
        return ESP_FAIL;
    }

    if (ctx.body_truncated) {
        out_response.error_message = "Response exceeds max_response_size";
        return ESP_ERR_INVALID_SIZE;
    }

    return Detail::parse_chat_response(ctx.body_buf, out_response);
}

} // namespace LLM
