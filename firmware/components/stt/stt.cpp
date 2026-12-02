#include "stt.hpp"
#include "stt_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <limits>
#include <memory>
#include <ranges>

#include "sdkconfig.h"
#include "esp_http_client.h"
#include "esp_log.h"
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif

namespace STT {

namespace {

constexpr const char *TAG = "stt";
constexpr size_t ERR_BODY_MAX_SIZE = 4096;
constexpr size_t UPLOAD_CHUNK_SIZE = 4096;
constexpr size_t READ_CHUNK_SIZE = 1024;
constexpr int KEEP_ALIVE_IDLE_SEC = 15;
constexpr int KEEP_ALIVE_INTERVAL_SEC = 5;
constexpr int KEEP_ALIVE_COUNT = 3;

struct HttpClientDeleter {
    void operator()(esp_http_client_handle_t h) const noexcept
    {
        if (h) {
            esp_http_client_close(h);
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

[[nodiscard]] std::string_view resolve_response_format(
    const std::optional<Params> &default_params,
    const std::optional<Params> &request_params) noexcept
{
    if (request_params && request_params->response_format &&
        !request_params->response_format->empty()) {
        return *request_params->response_format;
    }
    if (default_params && default_params->response_format &&
        !default_params->response_format->empty()) {
        return *default_params->response_format;
    }
    return ResponseFormat::JSON;
}

} // namespace

namespace Detail {

struct HttpSession {
    HttpClientPtr http;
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
        http.reset();
        url.clear();
        has_live_conn = false;
    }
};

} // namespace Detail

namespace {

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
                                             std::string_view content_type_header,
                                             bool is_stream,
                                             std::string_view response_format)
{
    esp_http_client_handle_t http = session.http.get();

    if (const auto err = esp_http_client_set_method(http, HTTP_METHOD_POST); err != ESP_OK) {
        return err;
    }
    if (const auto err = esp_http_client_set_header(http, "Connection", "keep-alive");
        err != ESP_OK) {
        return err;
    }

    const std::string content_type{content_type_header};
    if (const auto err = esp_http_client_set_header(http, "Content-Type", content_type.c_str());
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
        const char *accept = (response_format == ResponseFormat::TEXT ||
                              response_format == ResponseFormat::SRT ||
                              response_format == ResponseFormat::VTT)
                                 ? "text/plain"
                                 : "application/json";
        if (const auto err = esp_http_client_set_header(http, "Accept", accept);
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

    return ESP_OK;
}

[[nodiscard]] esp_err_t write_all(esp_http_client_handle_t http, std::span<const uint8_t> data)
{
    size_t offset = 0;
    while (offset < data.size()) {
        const size_t chunk = std::min(data.size() - offset, UPLOAD_CHUNK_SIZE);
        const int written = esp_http_client_write(
            http,
            reinterpret_cast<const char *>(data.data() + offset),
            static_cast<int>(chunk));
        if (written <= 0) {
            ESP_LOGE(TAG, "esp_http_client_write failed (written=%d)", written);
            return ESP_FAIL;
        }
        offset += static_cast<size_t>(written);
    }
    return ESP_OK;
}

[[nodiscard]] esp_err_t write_all(esp_http_client_handle_t http, std::string_view text)
{
    return write_all(http,
                     std::span<const uint8_t>{
                         reinterpret_cast<const uint8_t *>(text.data()),
                         text.size(),
                     });
}

[[nodiscard]] esp_err_t send_multipart_request(esp_http_client_handle_t http,
                                               const Detail::MultipartEnvelope &envelope,
                                               std::span<const uint8_t> wav_header,
                                               std::span<const uint8_t> audio_data)
{
    const size_t total_size =
        envelope.prefix.size() + wav_header.size() + audio_data.size() + envelope.suffix.size();
    if (total_size > static_cast<size_t>(std::numeric_limits<int>::max())) {
        return ESP_ERR_INVALID_SIZE;
    }

    if (const auto err = esp_http_client_open(http, static_cast<int>(total_size)); err != ESP_OK) {
        ESP_LOGE(TAG, "esp_http_client_open failed: %s", esp_err_to_name(err));
        return err;
    }

    if (const auto err = write_all(http, envelope.prefix); err != ESP_OK) {
        return err;
    }
    if (!wav_header.empty()) {
        if (const auto err = write_all(http, wav_header); err != ESP_OK) {
            return err;
        }
    }
    if (const auto err = write_all(http, audio_data); err != ESP_OK) {
        return err;
    }
    if (const auto err = write_all(http, envelope.suffix); err != ESP_OK) {
        return err;
    }

    if (const int64_t fetch_res = esp_http_client_fetch_headers(http); fetch_res < 0) {
        ESP_LOGE(TAG, "esp_http_client_fetch_headers failed (%lld)",
                 static_cast<long long>(fetch_res));
        return (fetch_res == -ESP_ERR_HTTP_EAGAIN) ? ESP_ERR_TIMEOUT : ESP_FAIL;
    }

    return ESP_OK;
}

[[nodiscard]] esp_err_t write_base64_stream(esp_http_client_handle_t http,
                                            std::span<const uint8_t> part1,
                                            std::span<const uint8_t> part2)
{
    // 768 bytes (multiple of 3) -> 1024 Base64 chars, keeping stack usage small
    constexpr size_t RAW_BLOCK_SIZE = 768;
    constexpr size_t B64_BLOCK_SIZE = (RAW_BLOCK_SIZE / 3) * 4;

    std::array<uint8_t, RAW_BLOCK_SIZE> raw_buf{};
    std::array<char, B64_BLOCK_SIZE> b64_buf{};
    size_t raw_fill = 0;

    auto feed = [&](std::span<const uint8_t> src) -> esp_err_t {
        size_t offset = 0;
        while (offset < src.size()) {
            const size_t space = raw_buf.size() - raw_fill;
            const size_t to_copy = std::min(space, src.size() - offset);
            std::copy_n(src.data() + offset, to_copy, raw_buf.data() + raw_fill);
            raw_fill += to_copy;
            offset += to_copy;

            if (raw_fill == raw_buf.size()) {
                const size_t encoded = Detail::base64_encode(raw_buf, b64_buf);
                if (encoded == 0) {
                    return ESP_FAIL;
                }
                if (const auto err = write_all(http, std::string_view{b64_buf.data(), encoded});
                    err != ESP_OK) {
                    return err;
                }
                raw_fill = 0;
            }
        }
        return ESP_OK;
    };

    if (!part1.empty()) {
        if (const auto err = feed(part1); err != ESP_OK) {
            return err;
        }
    }
    if (!part2.empty()) {
        if (const auto err = feed(part2); err != ESP_OK) {
            return err;
        }
    }
    if (raw_fill > 0) {
        const size_t encoded =
            Detail::base64_encode(std::span<const uint8_t>{raw_buf.data(), raw_fill}, b64_buf);
        if (encoded == 0) {
            return ESP_FAIL;
        }
        if (const auto err = write_all(http, std::string_view{b64_buf.data(), encoded});
            err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

[[nodiscard]] esp_err_t send_chat_audio_request(esp_http_client_handle_t http,
                                                const Detail::ChatAudioEnvelope &envelope,
                                                std::span<const uint8_t> wav_header,
                                                std::span<const uint8_t> audio_data)
{
    const size_t b64_size = Detail::base64_encoded_size(wav_header.size() + audio_data.size());
    const size_t total_size = envelope.prefix.size() + b64_size + envelope.suffix.size();
    if (total_size > static_cast<size_t>(std::numeric_limits<int>::max())) {
        return ESP_ERR_INVALID_SIZE;
    }

    if (const auto err = esp_http_client_open(http, static_cast<int>(total_size)); err != ESP_OK) {
        ESP_LOGE(TAG, "esp_http_client_open failed: %s", esp_err_to_name(err));
        return err;
    }

    if (const auto err = write_all(http, envelope.prefix); err != ESP_OK) {
        return err;
    }
    if (const auto err = write_base64_stream(http, wav_header, audio_data); err != ESP_OK) {
        return err;
    }
    if (const auto err = write_all(http, envelope.suffix); err != ESP_OK) {
        return err;
    }

    if (const int64_t fetch_res = esp_http_client_fetch_headers(http); fetch_res < 0) {
        ESP_LOGE(TAG, "esp_http_client_fetch_headers failed (%lld)",
                 static_cast<long long>(fetch_res));
        return (fetch_res == -ESP_ERR_HTTP_EAGAIN) ? ESP_ERR_TIMEOUT : ESP_FAIL;
    }

    return ESP_OK;
}

[[nodiscard]] esp_err_t read_response_body(esp_http_client_handle_t http,
                                           size_t max_size,
                                           std::string &out_body,
                                           bool &out_truncated)
{
    out_body.clear();
    out_truncated = false;

    std::array<char, READ_CHUNK_SIZE> buf{};
    while (true) {
        const int n = esp_http_client_read(http, buf.data(), static_cast<int>(buf.size()));
        if (n < 0) {
            ESP_LOGE(TAG, "esp_http_client_read failed (ret=%d)", n);
            return ESP_FAIL;
        }
        if (n == 0) {
            break;
        }

        const size_t chunk = static_cast<size_t>(n);
        if (out_body.size() >= max_size) {
            out_truncated = true;
        } else {
            const size_t avail = max_size - out_body.size();
            const size_t to_copy = std::min(chunk, avail);
            if (to_copy < chunk) {
                out_truncated = true;
            }
            out_body.append(buf.data(), to_copy);
        }
    }

    return ESP_OK;
}

template <typename SendFn>
[[nodiscard]] esp_err_t send_with_keepalive_retry(Detail::HttpSession &session, SendFn &&send_fn)
{
    const bool reused = session.has_live_conn;
    esp_err_t err = send_fn(session.http.get());
    if (err != ESP_OK && err != ESP_ERR_HTTP_EAGAIN && err != ESP_ERR_TIMEOUT && reused) {
        ESP_LOGW(TAG, "Keep-alive connection closed by peer (%s), reconnecting...",
                 esp_err_to_name(err));
        session.close_transport();
        err = send_fn(session.http.get());
    }
    if (err != ESP_OK) {
        session.close_transport();
    }
    return err;
}

[[nodiscard]] esp_err_t perform_transcribe(const Config &cfg,
                                           const std::optional<Params> &default_params,
                                           std::unique_ptr<Detail::HttpSession> &session,
                                           std::span<const uint8_t> wav_header,
                                           const AudioData &audio,
                                           const std::optional<Params> &params,
                                           Response &out_response)
{
    out_response = Response{};
    if (cfg.base_url.empty() || audio.data.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    const std::string url = Detail::build_endpoint_url(cfg.base_url, cfg.endpoint_path, cfg.api_mode);
    if (url.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    const std::string_view response_format =
        (cfg.api_mode == ApiMode::ChatCompletions)
            ? ResponseFormat::JSON
            : resolve_response_format(default_params, params);

    if (const auto err = ensure_http_session(cfg, url, session); err != ESP_OK) {
        out_response.error_message = esp_err_to_name(err);
        return err;
    }

    esp_err_t send_err = ESP_OK;

    if (cfg.api_mode == ApiMode::ChatCompletions) {
        Detail::ChatAudioEnvelope envelope;
        if (const auto err = Detail::build_chat_audio_envelope(
                cfg.model, default_params, params, audio.filename, audio.content_type, false, envelope);
            err != ESP_OK) {
            return err;
        }
        if (const auto err = prepare_http_request(cfg, *session, "application/json", false, response_format);
            err != ESP_OK) {
            return err;
        }
        send_err = send_with_keepalive_retry(*session, [&](esp_http_client_handle_t http) {
            return send_chat_audio_request(http, envelope, wav_header, audio.data);
        });
    } else {
        Detail::MultipartEnvelope envelope;
        if (const auto err = Detail::build_multipart_envelope(
                cfg.model, default_params, params, audio.filename, audio.content_type, false, envelope);
            err != ESP_OK) {
            return err;
        }
        const std::string content_type = "multipart/form-data; boundary=" + envelope.boundary;
        if (const auto err = prepare_http_request(cfg, *session, content_type, false, response_format);
            err != ESP_OK) {
            return err;
        }
        send_err = send_with_keepalive_retry(*session, [&](esp_http_client_handle_t http) {
            return send_multipart_request(http, envelope, wav_header, audio.data);
        });
    }

    if (send_err != ESP_OK) {
        out_response.error_message = esp_err_to_name(send_err);
        return send_err;
    }

    esp_http_client_handle_t http = session->http.get();
    const int status_code = esp_http_client_get_status_code(http);
    out_response.http_status = status_code;

    const bool is_2xx = (status_code >= 200 && status_code < 300);
    const size_t body_max = is_2xx
                                ? ((cfg.max_response_size > 0) ? cfg.max_response_size : DEFAULT_MAX_RESPONSE_SIZE)
                                : ERR_BODY_MAX_SIZE;

    std::string body_buf;
    bool body_truncated = false;
    if (const auto err = read_response_body(http, body_max, body_buf, body_truncated);
        err != ESP_OK) {
        session->close_transport();
        out_response.error_message = esp_err_to_name(err);
        return err;
    }

    if (esp_http_client_is_complete_data_received(http)) {
        session->has_live_conn = true;
    } else {
        session->close_transport();
    }

    if (!is_2xx) {
        out_response.error_message = Detail::extract_error_message(body_buf);
        ESP_LOGE(TAG, "STT API HTTP %d: %s", status_code, out_response.error_message.c_str());
        return ESP_FAIL;
    }

    if (body_truncated) {
        out_response.error_message = "Response exceeds max_response_size";
        return ESP_ERR_INVALID_SIZE;
    }

    const esp_err_t parse_err = Detail::parse_transcribe_response(body_buf, response_format, out_response);
    if (parse_err == ESP_OK && out_response.text.empty()) {
        const size_t preview_len = std::min<size_t>(body_buf.size(), 512);
        ESP_LOGW(TAG, "STT HTTP %d returned empty text; raw body: %.*s",
                 status_code, static_cast<int>(preview_len), body_buf.data());
    }
    return parse_err;
}

[[nodiscard]] esp_err_t perform_transcribe_stream(const Config &cfg,
                                                  const std::optional<Params> &default_params,
                                                  std::unique_ptr<Detail::HttpSession> &session,
                                                  std::span<const uint8_t> wav_header,
                                                  const AudioData &audio,
                                                  const std::optional<Params> &params,
                                                  const StreamCallback &callback)
{
    if (!callback || cfg.base_url.empty() || audio.data.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    const std::string url = Detail::build_endpoint_url(cfg.base_url, cfg.endpoint_path, cfg.api_mode);
    if (url.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    const std::string_view response_format =
        (cfg.api_mode == ApiMode::ChatCompletions)
            ? ResponseFormat::JSON
            : resolve_response_format(default_params, params);

    if (const auto err = ensure_http_session(cfg, url, session); err != ESP_OK) {
        return err;
    }

    Detail::SseParser sse{cfg.max_sse_line_size, callback};
    esp_err_t send_err = ESP_OK;

    if (cfg.api_mode == ApiMode::ChatCompletions) {
        Detail::ChatAudioEnvelope envelope;
        if (const auto err = Detail::build_chat_audio_envelope(
                cfg.model, default_params, params, audio.filename, audio.content_type, true, envelope);
            err != ESP_OK) {
            return err;
        }
        if (const auto err = prepare_http_request(cfg, *session, "application/json", true, response_format);
            err != ESP_OK) {
            return err;
        }
        send_err = send_with_keepalive_retry(*session, [&](esp_http_client_handle_t http) {
            return send_chat_audio_request(http, envelope, wav_header, audio.data);
        });
    } else {
        Detail::MultipartEnvelope envelope;
        if (const auto err = Detail::build_multipart_envelope(
                cfg.model, default_params, params, audio.filename, audio.content_type, true, envelope);
            err != ESP_OK) {
            return err;
        }
        const std::string content_type = "multipart/form-data; boundary=" + envelope.boundary;
        if (const auto err = prepare_http_request(cfg, *session, content_type, true, response_format);
            err != ESP_OK) {
            return err;
        }
        send_err = send_with_keepalive_retry(*session, [&](esp_http_client_handle_t http) {
            return send_multipart_request(http, envelope, wav_header, audio.data);
        });
    }

    if (send_err != ESP_OK) {
        const char *err_name = esp_err_to_name(send_err);
        callback(StreamEvent{
            .type = StreamEventType::Error,
            .delta = err_name,
            .usage = sse.usage(),
            .has_usage = sse.has_usage(),
            .http_status = 0,
        });
        return send_err;
    }

    esp_http_client_handle_t http = session->http.get();
    const int status_code = esp_http_client_get_status_code(http);
    sse.set_http_status(status_code);

    if (status_code < 200 || status_code >= 300) {
        std::string err_body;
        bool truncated = false;
        if (const auto err = read_response_body(http, ERR_BODY_MAX_SIZE, err_body, truncated);
            err != ESP_OK) {
            session->close_transport();
            ESP_LOGW(TAG, "Failed to read STT error response body: %s", esp_err_to_name(err));
        } else if (esp_http_client_is_complete_data_received(http)) {
            session->has_live_conn = true;
        } else {
            session->close_transport();
        }
        const std::string err_msg = Detail::extract_error_message(err_body);
        ESP_LOGE(TAG, "STT API HTTP %d: %s", status_code, err_msg.c_str());
        callback(StreamEvent{
            .type = StreamEventType::Error,
            .delta = err_msg,
            .usage = sse.usage(),
            .has_usage = sse.has_usage(),
            .http_status = status_code,
        });
        return ESP_FAIL;
    }

    std::array<char, READ_CHUNK_SIZE> buf{};
    bool read_eof = false;
    while (true) {
        const int n = esp_http_client_read(http, buf.data(), static_cast<int>(buf.size()));
        if (n < 0) {
            session->close_transport();
            const char *err_name = esp_err_to_name(ESP_FAIL);
            ESP_LOGE(TAG, "HTTP stream read failed (status=%d)", status_code);
            callback(StreamEvent{
                .type = StreamEventType::Error,
                .delta = err_name,
                .usage = sse.usage(),
                .has_usage = sse.has_usage(),
                .http_status = status_code,
            });
            return ESP_FAIL;
        }
        if (n == 0) {
            read_eof = true;
            break;
        }

        if (!sse.feed(std::string_view{buf.data(), static_cast<size_t>(n)})) {
            break;
        }
    }

    if (read_eof && esp_http_client_is_complete_data_received(http)) {
        session->has_live_conn = true;
    } else {
        session->close_transport();
    }

    if (sse.aborted()) {
        ESP_LOGD(TAG, "Stream aborted by callback");
        return ESP_OK;
    }
    if (sse.has_error()) {
        return ESP_FAIL;
    }

    sse.finish();
    return sse.has_error() ? ESP_FAIL : ESP_OK;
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

esp_err_t Client::transcribe(const TranscribeRequest &request, Response &out_response) const
{
    return transcribe(request.audio, out_response, request.params);
}

esp_err_t Client::transcribe(const AudioData &audio,
                             Response &out_response,
                             const std::optional<Params> &params) const
{
    return perform_transcribe(config_, default_params_, session_, {}, audio, params, out_response);
}

esp_err_t Client::transcribe_pcm(std::span<const uint8_t> pcm_data,
                                 const PcmFormat &format,
                                 Response &out_response,
                                 const std::optional<Params> &params) const
{
    out_response = Response{};
    if (pcm_data.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    std::array<uint8_t, Detail::WAV_HEADER_SIZE> wav_header{};
    if (const auto err = Detail::build_wav_header(format, pcm_data.size(), wav_header);
        err != ESP_OK) {
        return err;
    }

    AudioData audio{
        .data = pcm_data,
        .filename = std::string{DEFAULT_FILENAME},
        .content_type = std::string{DEFAULT_CONTENT_TYPE},
    };
    return perform_transcribe(
        config_, default_params_, session_, wav_header, audio, params, out_response);
}

esp_err_t Client::transcribe_pcm(std::span<const int16_t> pcm_samples,
                                 const PcmFormat &format,
                                 Response &out_response,
                                 const std::optional<Params> &params) const
{
    const std::span<const uint8_t> bytes{
        reinterpret_cast<const uint8_t *>(pcm_samples.data()),
        pcm_samples.size_bytes(),
    };
    return transcribe_pcm(bytes, format, out_response, params);
}

esp_err_t Client::transcribe_stream(const TranscribeRequest &request,
                                    const StreamCallback &callback) const
{
    return transcribe_stream(request.audio, callback, request.params);
}

esp_err_t Client::transcribe_stream(const AudioData &audio,
                                    const StreamCallback &callback,
                                    const std::optional<Params> &params) const
{
    return perform_transcribe_stream(config_, default_params_, session_, {}, audio, params, callback);
}

esp_err_t Client::transcribe_pcm_stream(std::span<const uint8_t> pcm_data,
                                        const PcmFormat &format,
                                        const StreamCallback &callback,
                                        const std::optional<Params> &params) const
{
    if (pcm_data.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    std::array<uint8_t, Detail::WAV_HEADER_SIZE> wav_header{};
    if (const auto err = Detail::build_wav_header(format, pcm_data.size(), wav_header);
        err != ESP_OK) {
        return err;
    }

    AudioData audio{
        .data = pcm_data,
        .filename = std::string{DEFAULT_FILENAME},
        .content_type = std::string{DEFAULT_CONTENT_TYPE},
    };
    return perform_transcribe_stream(
        config_, default_params_, session_, wav_header, audio, params, callback);
}

esp_err_t Client::transcribe_pcm_stream(std::span<const int16_t> pcm_samples,
                                        const PcmFormat &format,
                                        const StreamCallback &callback,
                                        const std::optional<Params> &params) const
{
    const std::span<const uint8_t> bytes{
        reinterpret_cast<const uint8_t *>(pcm_samples.data()),
        pcm_samples.size_bytes(),
    };
    return transcribe_pcm_stream(bytes, format, callback, params);
}

} // namespace STT
