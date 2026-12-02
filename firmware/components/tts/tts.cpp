#include "tts.hpp"
#include "tts_internal.hpp"

#include <algorithm>
#include <cctype>
#include <memory>
#include <ranges>
#include <utility>

#include "sdkconfig.h"
#include "esp_http_client.h"
#include "esp_log.h"
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif

namespace TTS {

namespace {

constexpr const char *TAG = "tts";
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

[[nodiscard]] bool iequals(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) {
        return false;
    }
    return std::ranges::equal(a, b, [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) ==
               std::tolower(static_cast<unsigned char>(y));
    });
}

[[nodiscard]] bool is_https_url(std::string_view url) noexcept
{
    constexpr std::string_view HTTPS_PREFIX = "https://";
    return url.size() >= HTTPS_PREFIX.size() && iequals(url.substr(0, HTTPS_PREFIX.size()), HTTPS_PREFIX);
}

enum class TransportMode {
    ChatStream = 0,
    ChatUnary,
    SpeechStream,
    SpeechUnary,
};

struct HttpContext {
    TransportMode mode = TransportMode::ChatStream;
    int http_status = 0;
    bool status_captured = false;
    bool callback_invoked = false;

    std::optional<Detail::SseParser> sse;
    StreamCallback raw_audio_callback;
    bool callback_aborted = false;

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

void append_body_limited(HttpContext &ctx, std::string_view chunk)
{
    if (ctx.body_buf.size() >= ctx.body_max) {
        ctx.body_truncated = true;
        return;
    }
    const size_t avail = ctx.body_max - ctx.body_buf.size();
    const size_t to_copy = std::min(chunk.size(), avail);
    if (to_copy < chunk.size()) {
        ctx.body_truncated = true;
    }
    ctx.body_buf.append(chunk.data(), to_copy);
}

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
            if (ctx->sse) {
                ctx->sse->set_http_status(ctx->http_status);
            }
        }

        if (evt->data && evt->data_len > 0) {
            const bool is_2xx = (ctx->http_status >= 200 && ctx->http_status < 300);
            const std::string_view chunk{static_cast<const char *>(evt->data),
                                         static_cast<size_t>(evt->data_len)};

            if (!is_2xx) {
                append_body_limited(*ctx, chunk);
                break;
            }

            switch (ctx->mode) {
            case TransportMode::ChatStream:
                if (ctx->sse) {
                    ctx->callback_invoked = true;
                    if (!ctx->sse->feed(chunk)) {
                        esp_http_client_close(evt->client);
                        return ESP_FAIL;
                    }
                }
                break;

            case TransportMode::SpeechStream:
                if (ctx->raw_audio_callback) {
                    ctx->callback_invoked = true;
                    StreamEvent ev{};
                    ev.type = StreamEventType::Audio;
                    ev.audio = std::span<const uint8_t>{
                        reinterpret_cast<const uint8_t *>(evt->data),
                        static_cast<size_t>(evt->data_len),
                    };
                    ev.http_status = ctx->http_status;
                    if (!ctx->raw_audio_callback(ev)) {
                        ctx->callback_aborted = true;
                        esp_http_client_close(evt->client);
                        return ESP_FAIL;
                    }
                }
                break;

            case TransportMode::ChatUnary:
            case TransportMode::SpeechUnary:
                append_body_limited(*ctx, chunk);
                break;
            }
        }
        break;

    case HTTP_EVENT_ON_FINISH:
        if (!ctx->status_captured) {
            ctx->http_status = esp_http_client_get_status_code(evt->client);
            ctx->status_captured = true;
            if (ctx->sse) {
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
                                             bool accept_sse)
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

    if (accept_sse) {
        if (const auto err = esp_http_client_set_header(http, "Accept", "text/event-stream");
            err != ESP_OK) {
            return err;
        }
    } else {
        (void)esp_http_client_delete_header(http, "Accept");
    }

    if (!cfg.api_key.empty()) {
        std::string auth;
        auth.reserve(7U + cfg.api_key.size());
        auth.append("Bearer ");
        auth.append(cfg.api_key);
        if (const auto err = esp_http_client_set_header(http, "Authorization", auth.c_str());
            err != ESP_OK) {
            return err;
        }
    } else {
        (void)esp_http_client_delete_header(http, "Authorization");
    }

    for (const auto &[k, v] : cfg.extra_headers) {
        if (k.empty()) {
            continue;
        }
        if (const auto err = esp_http_client_set_header(http, k.c_str(), v.c_str());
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
        reused && !ctx.status_captured && !ctx.callback_invoked && !ctx.callback_aborted) {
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

void emit_stream_error(const StreamCallback &cb, int http_status, std::string_view msg)
{
    if (!cb) {
        return;
    }
    StreamEvent ev{};
    ev.type = StreamEventType::Error;
    ev.http_status = http_status;
    ev.error_message = msg;
    (void)cb(ev);
}

} // namespace

Client::Client(Config config)
    : config_(std::move(config))
{
}

Client::~Client() = default;
Client::Client(Client &&) noexcept = default;
Client &Client::operator=(Client &&) noexcept = default;

void Client::close_connection() noexcept
{
    if (session_) {
        session_->reset();
    }
}

esp_err_t Client::synthesize_stream(std::string_view text,
                                    StreamCallback on_event,
                                    const Params &params) const
{
    if (config_.base_url.empty()) {
        ESP_LOGE(TAG, "base_url is empty");
        return ESP_ERR_INVALID_ARG;
    }

    std::string payload;
    const esp_err_t build_err = (config_.api_mode == ApiMode::AudioSpeech)
        ? Detail::build_speech_request_body(config_, text, params, payload)
        : Detail::build_chat_request_body(config_, text, params, true, payload);
    if (build_err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to build TTS request body: %s", esp_err_to_name(build_err));
        return build_err;
    }

    const std::string url =
        Detail::build_endpoint_url(config_.base_url, config_.endpoint_path, config_.api_mode);

    if (const auto err = ensure_http_session(config_, url, session_); err != ESP_OK) {
        return err;
    }
    if (const auto err = prepare_http_request(
            config_, *session_, payload, config_.api_mode == ApiMode::ChatCompletions);
        err != ESP_OK) {
        return err;
    }

    HttpContext ctx{};
    ctx.body_max =
        (config_.max_response_size > 0) ? config_.max_response_size : DEFAULT_MAX_RESPONSE_SIZE;
    if (config_.api_mode == ApiMode::AudioSpeech) {
        ctx.mode = TransportMode::SpeechStream;
        ctx.raw_audio_callback = on_event;
    } else {
        ctx.mode = TransportMode::ChatStream;
        ctx.sse.emplace(on_event, config_.max_sse_line_size);
    }

    ActiveContextGuard ctx_guard{*session_, ctx};
    const esp_err_t perform_err = perform_with_keepalive_retry(*session_, ctx);
    if (!ctx.status_captured) {
        ctx.http_status = esp_http_client_get_status_code(session_->http.get());
        ctx.status_captured = true;
    }

    if (ctx.callback_aborted || (ctx.sse && ctx.sse->aborted())) {
        session_->close_transport();
        return ESP_OK;
    }

    if (perform_err != ESP_OK) {
        session_->close_transport();
    } else {
        session_->has_live_conn = true;
    }

    if (ctx.sse && ctx.sse->saw_error()) {
        return ESP_FAIL;
    }

    if (perform_err != ESP_OK) {
        const std::string err_msg =
            std::string{"HTTP request failed: "} + esp_err_to_name(perform_err);
        ESP_LOGE(TAG, "%s", err_msg.c_str());
        emit_stream_error(on_event, ctx.http_status, err_msg);
        return perform_err;
    }

    if (ctx.http_status < 200 || ctx.http_status >= 300) {
        const std::string err_msg = Detail::extract_error_message(ctx.body_buf, ctx.http_status);
        ESP_LOGE(TAG, "TTS HTTP error %d: %s", ctx.http_status, err_msg.c_str());
        emit_stream_error(on_event, ctx.http_status, err_msg);
        return ESP_FAIL;
    }

    if (ctx.mode == TransportMode::SpeechStream) {
        if (on_event) {
            StreamEvent done{};
            done.type = StreamEventType::Done;
            done.http_status = ctx.http_status;
            (void)on_event(done);
        }
        return ESP_OK;
    }

    if (ctx.sse) {
        ctx.sse->finish();
        if (ctx.sse->saw_error()) {
            return ESP_FAIL;
        }
    }

    return ESP_OK;
}

esp_err_t Client::synthesize(std::string_view text,
                             Response &out_response,
                             const Params &params) const
{
    out_response = Response{};

    if (config_.base_url.empty()) {
        out_response.error_message = "base_url is empty";
        return ESP_ERR_INVALID_ARG;
    }

    std::string payload;
    const esp_err_t build_err = (config_.api_mode == ApiMode::AudioSpeech)
        ? Detail::build_speech_request_body(config_, text, params, payload)
        : Detail::build_chat_request_body(config_, text, params, false, payload);
    if (build_err != ESP_OK) {
        out_response.error_message = "Failed to build TTS request body";
        return build_err;
    }

    const std::string url =
        Detail::build_endpoint_url(config_.base_url, config_.endpoint_path, config_.api_mode);

    if (const auto err = ensure_http_session(config_, url, session_); err != ESP_OK) {
        out_response.error_message = "Failed to initialize HTTP client";
        return err;
    }
    if (const auto err = prepare_http_request(config_, *session_, payload, false); err != ESP_OK) {
        out_response.error_message = "Failed to configure HTTP request";
        return err;
    }

    HttpContext ctx{};
    ctx.mode = (config_.api_mode == ApiMode::AudioSpeech) ? TransportMode::SpeechUnary
                                                          : TransportMode::ChatUnary;
    ctx.body_max =
        (config_.max_response_size > 0) ? config_.max_response_size : DEFAULT_MAX_RESPONSE_SIZE;

    ActiveContextGuard ctx_guard{*session_, ctx};
    const esp_err_t perform_err = perform_with_keepalive_retry(*session_, ctx);
    if (!ctx.status_captured) {
        ctx.http_status = esp_http_client_get_status_code(session_->http.get());
        ctx.status_captured = true;
    }
    out_response.http_status = ctx.http_status;

    if (perform_err != ESP_OK) {
        session_->close_transport();
        out_response.error_message =
            std::string{"HTTP request failed: "} + esp_err_to_name(perform_err);
        return perform_err;
    }

    session_->has_live_conn = true;

    if (ctx.http_status < 200 || ctx.http_status >= 300) {
        out_response.error_message = Detail::extract_error_message(ctx.body_buf, ctx.http_status);
        return ESP_FAIL;
    }

    if (ctx.body_truncated) {
        out_response.error_message = "TTS response exceeds max_response_size";
        return ESP_ERR_NO_MEM;
    }

    if (config_.api_mode == ApiMode::AudioSpeech) {
        out_response.audio.assign(ctx.body_buf.begin(), ctx.body_buf.end());
        return ESP_OK;
    }

    return Detail::parse_chat_completion_response(ctx.body_buf, ctx.http_status, out_response);
}

} // namespace TTS
