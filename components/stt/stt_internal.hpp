#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "esp_err.h"
#include "stt.hpp"

namespace STT::Detail {

inline constexpr size_t WAV_HEADER_SIZE = 44;

struct MultipartEnvelope {
    std::string boundary;
    std::string prefix;
    std::string suffix;
};

struct ChatAudioEnvelope {
    std::string prefix;
    std::string suffix;
};

[[nodiscard]] constexpr size_t base64_encoded_size(size_t raw_size) noexcept
{
    return ((raw_size + 2U) / 3U) * 4U;
}

[[nodiscard]] size_t base64_encode(std::span<const uint8_t> input, std::span<char> output) noexcept;

[[nodiscard]] std::string build_endpoint_url(std::string_view base_url,
                                             std::string_view endpoint_path,
                                             ApiMode api_mode);

[[nodiscard]] esp_err_t build_wav_header(const PcmFormat &format,
                                         size_t pcm_byte_size,
                                         std::array<uint8_t, WAV_HEADER_SIZE> &out_header);

[[nodiscard]] esp_err_t build_multipart_envelope(std::string_view default_model,
                                                 const std::optional<Params> &default_params,
                                                 const std::optional<Params> &request_params,
                                                 std::string_view filename,
                                                 std::string_view content_type,
                                                 bool stream,
                                                 MultipartEnvelope &out_envelope);

[[nodiscard]] esp_err_t build_chat_audio_envelope(std::string_view default_model,
                                                  const std::optional<Params> &default_params,
                                                  const std::optional<Params> &request_params,
                                                  std::string_view filename,
                                                  std::string_view content_type,
                                                  bool stream,
                                                  ChatAudioEnvelope &out_envelope);

[[nodiscard]] std::string extract_error_message(std::string_view body);

[[nodiscard]] esp_err_t parse_transcribe_response(std::string_view body,
                                                  std::string_view response_format,
                                                  Response &out_response);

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
    Usage usage_;
    bool has_usage_ = false;

    bool seen_data_event_ = false;
    bool seen_delta_ = false;
    bool done_emitted_ = false;
    bool aborted_ = false;
    bool has_error_ = false;
};

} // namespace STT::Detail
