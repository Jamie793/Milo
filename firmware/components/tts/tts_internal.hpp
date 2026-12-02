#pragma once

#include "tts.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace TTS::Detail {

[[nodiscard]] std::string build_endpoint_url(std::string_view base_url,
                                             std::string_view endpoint_path,
                                             ApiMode api_mode);

[[nodiscard]] esp_err_t build_chat_request_body(const Config &config,
                                                std::string_view text,
                                                const Params &params,
                                                bool stream,
                                                std::string &out_body);

[[nodiscard]] esp_err_t build_speech_request_body(const Config &config,
                                                  std::string_view text,
                                                  const Params &params,
                                                  std::string &out_body);

[[nodiscard]] std::string extract_error_message(std::string_view body, int http_status);

[[nodiscard]] esp_err_t parse_chat_completion_response(std::string_view body,
                                                       int http_status,
                                                       Response &out_response);

/**
 * @brief Incremental Base64 decoder that handles arbitrary chunk boundaries.
 */
class Base64StreamDecoder {
public:
    void reset() noexcept
    {
        quantum_len_ = 0;
    }

    /**
     * @brief Decode base64 text chunk into out_bytes (appends to out_bytes).
     * @return true on valid input, false on malformed base64 character.
     */
    [[nodiscard]] bool decode(std::string_view b64, std::vector<uint8_t> &out_bytes);

private:
    std::array<char, 4> quantum_{};
    size_t quantum_len_ = 0;
};

/**
 * @brief Incremental SSE / JSON audio stream parser for ChatCompletions responses.
 *
 * Streams `audio.data` base64 payloads directly into the audio callback with O(1) memory,
 * so arbitrarily large single-line SSE events or non-streaming JSON bodies never exceed
 * line buffer limits or exhaust SRAM.
 */
class SseParser {
public:
    SseParser(StreamCallback callback, size_t max_line_size);

    void set_http_status(int status) noexcept { http_status_ = status; }

    /**
     * @brief Feed an HTTP chunk into the streaming parser.
     * @return true to continue receiving, false if aborted by callback or error.
     */
    [[nodiscard]] bool feed(std::string_view chunk);

    /**
     * @brief Flush any remaining buffered data and emit Done if needed.
     */
    void finish();

    [[nodiscard]] bool aborted() const noexcept { return aborted_; }
    [[nodiscard]] bool saw_error() const noexcept { return saw_error_; }
    [[nodiscard]] bool saw_done() const noexcept { return saw_done_; }
    [[nodiscard]] bool saw_any_sse_data() const noexcept { return saw_any_sse_data_; }
    [[nodiscard]] const std::string &error_message() const noexcept { return error_message_; }

private:
    enum class JsonExpect {
        None = 0,
        ColonAfterKey,
        ValueAfterKey,
    };

    [[nodiscard]] bool process_non_audio_char(char c);
    [[nodiscard]] bool process_audio_data_chunk(std::string_view b64_slice);
    [[nodiscard]] bool flush_decoded_audio();
    [[nodiscard]] bool process_line(std::string_view line);
    [[nodiscard]] bool process_data_payload(std::string_view payload);
    [[nodiscard]] bool emit_event(const StreamEvent &event);

    StreamCallback callback_;
    size_t max_line_size_ = DEFAULT_MAX_SSE_LINE_SIZE;
    int http_status_ = 0;

    std::string line_buf_;
    std::string event_data_;
    std::string fallback_json_;
    std::string last_finish_reason_;
    std::string error_message_;
    std::vector<uint8_t> decode_buf_;
    Base64StreamDecoder b64_decoder_;

    // Lightweight JSON lexical state to intercept audio.data base64 values inline
    bool in_string_ = false;
    bool string_escape_ = false;
    bool in_audio_data_ = false;
    bool audio_escape_ = false;
    int brace_depth_ = 0;
    int audio_obj_depth_ = -1;
    JsonExpect json_expect_ = JsonExpect::None;
    std::string current_token_;
    std::string pending_key_;

    bool aborted_ = false;
    bool saw_error_ = false;
    bool saw_done_ = false;
    bool saw_any_sse_data_ = false;
    bool saw_any_audio_ = false;
};

} // namespace TTS::Detail
