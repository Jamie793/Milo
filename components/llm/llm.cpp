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

    std::optional<Detail::SseParser> sse;

    std::string body_buf;
    size_t body_max = ERR_BODY_MAX_SIZE;
    bool body_truncated = false;
};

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
            if (ctx->is_stream && ctx->sse) {
                ctx->sse->set_http_status(ctx->http_status);
            }
        }

        if (evt->data && evt->data_len > 0) {
            const bool is_2xx = (ctx->http_status >= 200 && ctx->http_status < 300);
            const std::string_view chunk{static_cast<const char *>(evt->data),
                                         static_cast<size_t>(evt->data_len)};
            if (ctx->is_stream && is_2xx && ctx->sse) {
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

[[nodiscard]] esp_err_t setup_http_client(const Config &cfg,
                                          const std::string &url,
                                          const std::string &payload,
                                          bool is_stream,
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

    if (is_stream) {
        if (const auto err = esp_http_client_set_header(http.get(), "Accept", "text/event-stream");
            err != ESP_OK) {
            return err;
        }
        if (const auto err = esp_http_client_set_header(http.get(), "Cache-Control", "no-cache");
            err != ESP_OK) {
            return err;
        }
    } else if (const auto err = esp_http_client_set_header(http.get(), "Accept", "application/json");
               err != ESP_OK) {
        return err;
    }

    if (!cfg.api_key.empty()) {
        const std::string auth = "Bearer " + cfg.api_key;
        if (const auto err = esp_http_client_set_header(http.get(), "Authorization", auth.c_str());
            err != ESP_OK) {
            return err;
        }
    }

    for (const auto &[key, value] : cfg.extra_headers) {
        if (key.empty()) {
            return ESP_ERR_INVALID_ARG;
        }
        if (const auto err = esp_http_client_set_header(http.get(), key.c_str(), value.c_str());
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

} // namespace

Client::Client(Config config) : config_(std::move(config)) {}

void Client::set_config(Config config) { config_ = std::move(config); }

void Client::set_base_url(std::string base_url) { config_.base_url = std::move(base_url); }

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

    HttpContext ctx;
    ctx.is_stream = true;
    ctx.body_max = ERR_BODY_MAX_SIZE;
    ctx.sse.emplace(config_.max_sse_line_size, callback);

    HttpClientPtr http;
    if (const auto err = setup_http_client(config_, url, payload, true, ctx, http);
        err != ESP_OK) {
        return err;
    }

    const esp_err_t perform_err = esp_http_client_perform(http.get());
    if (ctx.http_status == 0) {
        ctx.http_status = esp_http_client_get_status_code(http.get());
        ctx.sse->set_http_status(ctx.http_status);
    }

    if (ctx.sse->aborted()) {
        ESP_LOGD(TAG, "Stream aborted by callback");
        return ESP_OK;
    }

    if (ctx.sse->has_error()) {
        return ESP_FAIL;
    }

    if (perform_err != ESP_OK) {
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

    HttpContext ctx;
    ctx.is_stream = false;
    ctx.body_max = (config_.max_response_size > 0) ? config_.max_response_size : DEFAULT_MAX_RESPONSE_SIZE;

    HttpClientPtr http;
    if (const auto err = setup_http_client(config_, url, payload, false, ctx, http);
        err != ESP_OK) {
        return err;
    }

    const esp_err_t perform_err = esp_http_client_perform(http.get());
    if (ctx.http_status == 0) {
        ctx.http_status = esp_http_client_get_status_code(http.get());
    }
    out_response.http_status = ctx.http_status;

    if (perform_err != ESP_OK) {
        const char *err_name = esp_err_to_name(perform_err);
        ESP_LOGE(TAG, "HTTP chat request failed: %s (status=%d)", err_name, ctx.http_status);
        out_response.error_message = err_name;
        return perform_err;
    }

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
