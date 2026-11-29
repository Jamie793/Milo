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

    std::optional<Detail::SseParser> sse;
    StreamCallback raw_audio_callback;
    bool callback_aborted = false;

    std::string body_buf;
    size_t body_max = ERR_BODY_MAX_SIZE;
    bool body_truncated = false;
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
    auto *ctx = static_cast<HttpContext *>(evt->user_data);
    if (!ctx) {
        return ESP_OK;
    }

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
                    if (!ctx->sse->feed(chunk)) {
                        esp_http_client_close(evt->client);
                        return ESP_FAIL;
                    }
                }
                break;

            case TransportMode::SpeechStream:
                if (ctx->raw_audio_callback) {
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

[[nodiscard]] esp_err_t setup_http_client(const Config &cfg,
                                          const std::string &url,
                                          const std::string &payload,
                                          bool accept_sse,
                                          HttpContext &ctx,
                                          HttpClientPtr &out_http)
{
    esp_http_client_config_t http_cfg{};
    http_cfg.url = url.c_str();
    http_cfg.method = HTTP_METHOD_POST;
    http_cfg.timeout_ms = (cfg.timeout_ms > 0) ? cfg.timeout_ms : DEFAULT_TIMEOUT_MS;
    http_cfg.buffer_size = (cfg.rx_buffer_size > 0) ? cfg.rx_buffer_size : DEFAULT_RX_BUFFER_SIZE;
    http_cfg.buffer_size_tx = (cfg.tx_buffer_size > 0) ? cfg.tx_buffer_size : DEFAULT_TX_BUFFER_SIZE;
    http_cfg.event_handler = http_event_handler;
    http_cfg.user_data = &ctx;
    http_cfg.skip_cert_common_name_check = cfg.skip_cert_common_name_check;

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

    if (const auto err = esp_http_client_set_header(http.get(), "Content-Type", "application/json");
        err != ESP_OK) {
        return err;
    }

    if (accept_sse) {
        if (const auto err = esp_http_client_set_header(http.get(), "Accept", "text/event-stream");
            err != ESP_OK) {
            return err;
        }
    }

    if (!cfg.api_key.empty()) {
        std::string auth;
        auth.reserve(7U + cfg.api_key.size());
        auth.append("Bearer ");
        auth.append(cfg.api_key);
        if (const auto err = esp_http_client_set_header(http.get(), "Authorization", auth.c_str());
            err != ESP_OK) {
            return err;
        }
    }

    for (const auto &[k, v] : cfg.extra_headers) {
        if (k.empty()) {
            continue;
        }
        if (const auto err = esp_http_client_set_header(http.get(), k.c_str(), v.c_str());
            err != ESP_OK) {
            return err;
        }
    }

    if (const auto err = esp_http_client_set_post_field(
            http.get(), payload.c_str(), static_cast<int>(payload.size()));
        err != ESP_OK) {
        return err;
    }

    out_http = std::move(http);
    return ESP_OK;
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

    HttpClientPtr http;
    if (const auto err = setup_http_client(
            config_, url, payload, config_.api_mode == ApiMode::ChatCompletions, ctx, http);
        err != ESP_OK) {
        return err;
    }

    const esp_err_t perform_err = esp_http_client_perform(http.get());
    if (!ctx.status_captured) {
        ctx.http_status = esp_http_client_get_status_code(http.get());
        ctx.status_captured = true;
    }

    if (ctx.callback_aborted || (ctx.sse && ctx.sse->aborted())) {
        return ESP_OK;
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

    HttpContext ctx{};
    ctx.mode = (config_.api_mode == ApiMode::AudioSpeech) ? TransportMode::SpeechUnary
                                                          : TransportMode::ChatUnary;
    ctx.body_max =
        (config_.max_response_size > 0) ? config_.max_response_size : DEFAULT_MAX_RESPONSE_SIZE;

    HttpClientPtr http;
    if (const auto err = setup_http_client(config_, url, payload, false, ctx, http);
        err != ESP_OK) {
        out_response.error_message = "Failed to initialize HTTP client";
        return err;
    }

    const esp_err_t perform_err = esp_http_client_perform(http.get());
    if (!ctx.status_captured) {
        ctx.http_status = esp_http_client_get_status_code(http.get());
        ctx.status_captured = true;
    }
    out_response.http_status = ctx.http_status;

    if (perform_err != ESP_OK) {
        out_response.error_message =
            std::string{"HTTP request failed: "} + esp_err_to_name(perform_err);
        return perform_err;
    }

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
