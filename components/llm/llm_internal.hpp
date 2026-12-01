#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "esp_err.h"
#include "llm.hpp"

namespace LLM::Detail {

[[nodiscard]] std::string build_endpoint_url(std::string_view base_url,
                                             std::string_view endpoint_path);

[[nodiscard]] esp_err_t build_request_json(std::string_view default_model,
                                           const std::optional<Params> &default_params,
                                           std::span<const Message> messages,
                                           const std::optional<Params> &request_params,
                                           bool stream,
                                           std::string &out_json);

[[nodiscard]] std::string extract_error_message(std::string_view body);

[[nodiscard]] esp_err_t parse_chat_response(std::string_view body, Response &out_response);

class SseParser {
public:
    SseParser(size_t max_line_size, StreamCallback callback);

    void set_http_status(int http_status) noexcept { http_status_ = http_status; }

    /**
     * @brief Feed de-chunked HTTP body bytes into the incremental SSE parser.
     * @return true to keep streaming, false if aborted or fatal error occurred.
     */
    [[nodiscard]] bool feed(std::string_view data);

    /** @brief Flush trailing line buffer and emit Done if not yet emitted. */
    void finish();

    [[nodiscard]] bool aborted() const noexcept { return aborted_; }
    [[nodiscard]] bool done() const noexcept { return done_emitted_; }
    [[nodiscard]] bool has_finish_reason() const noexcept { return !finish_reason_.empty(); }
    [[nodiscard]] bool has_error() const noexcept { return has_error_; }
    [[nodiscard]] bool has_usage() const noexcept { return has_usage_; }
    [[nodiscard]] const Usage &usage() const noexcept { return usage_; }

private:
    bool emit(const StreamEvent &event);
    void emit_error(std::string_view message);
    void emit_done();
    void handle_json_payload(std::string_view json_str);
    void process_line(std::string_view line);

    std::string line_buf_;
    size_t max_line_size_ = DEFAULT_MAX_SSE_LINE_SIZE;
    StreamCallback callback_;

    int http_status_ = 0;
    std::string finish_reason_;
    Usage usage_;
    bool has_usage_ = false;

    bool seen_data_event_ = false;
    bool done_emitted_ = false;
    bool aborted_ = false;
    bool has_error_ = false;
};

} // namespace LLM::Detail
