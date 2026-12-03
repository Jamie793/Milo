#include "tts_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "cJSON.h"

namespace TTS::Detail {

namespace {

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

struct JsonDeleter {
    void operator()(cJSON *ptr) const noexcept { cJSON_Delete(ptr); }
};
using JsonPtr = std::unique_ptr<cJSON, JsonDeleter>;

struct CStringDeleter {
    void operator()(char *ptr) const noexcept
    {
        if (ptr) {
            cJSON_free(ptr);
        }
    }
};
using CStringPtr = std::unique_ptr<char, CStringDeleter>;

[[nodiscard]] constexpr int8_t b64_char_value(unsigned char c) noexcept
{
    if (c >= 'A' && c <= 'Z') {
        return static_cast<int8_t>(c - 'A');
    }
    if (c >= 'a' && c <= 'z') {
        return static_cast<int8_t>(c - 'a' + 26);
    }
    if (c >= '0' && c <= '9') {
        return static_cast<int8_t>(c - '0' + 52);
    }
    if (c == '+' || c == '-') {
        return 62;
    }
    if (c == '/' || c == '_') {
        return 63;
    }
    return -1;
}

[[nodiscard]] bool json_set_item(cJSON *root, const char *key, cJSON *item)
{
    if (!root || !key || !item) {
        cJSON_Delete(item);
        return false;
    }
    const bool ok = cJSON_HasObjectItem(root, key)
                        ? cJSON_ReplaceItemInObjectCaseSensitive(root, key, item)
                        : cJSON_AddItemToObject(root, key, item);
    if (!ok) {
        cJSON_Delete(item);
    }
    return ok;
}

[[nodiscard]] cJSON *param_value_to_json(const ParamValue &val)
{
    return std::visit(
        Overloaded{
            [](std::monostate) -> cJSON * { return cJSON_CreateNull(); },
            [](bool b) -> cJSON * { return cJSON_CreateBool(b); },
            [](int64_t n) -> cJSON * { return cJSON_CreateNumber(static_cast<double>(n)); },
            [](double d) -> cJSON * { return cJSON_CreateNumber(d); },
            [](const std::string &s) -> cJSON * { return cJSON_CreateString(s.c_str()); },
            [](const RawJson &raw) -> cJSON * {
                if (raw.json.empty()) {
                    return nullptr;
                }
                return cJSON_ParseWithLength(raw.json.data(), raw.json.size());
            },
        },
        val.storage());
}

[[nodiscard]] esp_err_t merge_custom_json(cJSON *root, const Params &params)
{
    if (!params.extra_json.empty()) {
        JsonPtr extra{cJSON_ParseWithLength(params.extra_json.data(), params.extra_json.size())};
        if (!extra || !cJSON_IsObject(extra.get())) {
            return ESP_ERR_INVALID_ARG;
        }
        cJSON *child = extra->child;
        while (child) {
            cJSON *next = child->next;
            cJSON *dup = cJSON_Duplicate(child, true);
            if (!dup || !json_set_item(root, child->string, dup)) {
                return ESP_ERR_NO_MEM;
            }
            child = next;
        }
    }

    for (const auto &[key, val] : params.custom) {
        if (key.empty()) {
            return ESP_ERR_INVALID_ARG;
        }
        cJSON *item = param_value_to_json(val);
        if (!item) {
            return ESP_ERR_INVALID_ARG;
        }
        if (!json_set_item(root, key.c_str(), item)) {
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

[[nodiscard]] bool parse_usage_obj(const cJSON *usage_obj, Usage &out_usage)
{
    if (!cJSON_IsObject(usage_obj)) {
        return false;
    }

    bool found = false;
    out_usage = Usage{};

    if (const auto *prompt = cJSON_GetObjectItemCaseSensitive(usage_obj, "prompt_tokens");
        cJSON_IsNumber(prompt)) {
        out_usage.prompt_tokens = prompt->valueint;
        found = true;
    } else if (const auto *input = cJSON_GetObjectItemCaseSensitive(usage_obj, "input_tokens");
               cJSON_IsNumber(input)) {
        out_usage.prompt_tokens = input->valueint;
        found = true;
    }

    if (const auto *completion = cJSON_GetObjectItemCaseSensitive(usage_obj, "completion_tokens");
        cJSON_IsNumber(completion)) {
        out_usage.completion_tokens = completion->valueint;
        found = true;
    } else if (const auto *output = cJSON_GetObjectItemCaseSensitive(usage_obj, "output_tokens");
               cJSON_IsNumber(output)) {
        out_usage.completion_tokens = output->valueint;
        found = true;
    }

    if (const auto *total = cJSON_GetObjectItemCaseSensitive(usage_obj, "total_tokens");
        cJSON_IsNumber(total)) {
        out_usage.total_tokens = total->valueint;
        found = true;
    }
    return found;
}

[[nodiscard]] std::optional<std::string> extract_error_from_json(const cJSON *root)
{
    if (!cJSON_IsObject(root)) {
        return std::nullopt;
    }
    if (const auto *err = cJSON_GetObjectItemCaseSensitive(root, "error"); cJSON_IsObject(err)) {
        if (const auto *msg = cJSON_GetObjectItemCaseSensitive(err, "message");
            cJSON_IsString(msg) && msg->valuestring && msg->valuestring[0] != '\0') {
            return std::string{msg->valuestring};
        }
        if (const auto *type = cJSON_GetObjectItemCaseSensitive(err, "type");
            cJSON_IsString(type) && type->valuestring && type->valuestring[0] != '\0') {
            return std::string{type->valuestring};
        }
    } else if (cJSON_IsString(err) && err->valuestring && err->valuestring[0] != '\0') {
        return std::string{err->valuestring};
    }

    if (const auto *msg = cJSON_GetObjectItemCaseSensitive(root, "message");
        cJSON_IsString(msg) && msg->valuestring && msg->valuestring[0] != '\0') {
        return std::string{msg->valuestring};
    }
    return std::nullopt;
}

[[nodiscard]] std::string_view trim_ascii(std::string_view s) noexcept
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

} // namespace

std::string build_endpoint_url(std::string_view base_url,
                               std::string_view endpoint_path,
                               ApiMode api_mode)
{
    std::string url{base_url};
    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }
    if (url.empty()) {
        return {};
    }

    std::string_view path = !endpoint_path.empty()
        ? endpoint_path
        : (api_mode == ApiMode::AudioSpeech ? DEFAULT_SPEECH_ENDPOINT_PATH
                                            : DEFAULT_CHAT_ENDPOINT_PATH);

    if (!path.empty()) {
        std::string normalized;
        if (path.front() != '/') {
            normalized.push_back('/');
        }
        normalized.append(path);
        while (normalized.size() > 1U && normalized.back() == '/') {
            normalized.pop_back();
        }
        if (!std::string_view{url}.ends_with(normalized)) {
            url.append(normalized);
        }
    }
    return url;
}

esp_err_t build_chat_request_body(const Config &config,
                                  std::string_view text,
                                  const Params &params,
                                  bool stream,
                                  std::string &out_body)
{
    const std::string_view model =
        (params.model && !params.model->empty()) ? std::string_view{*params.model}
                                                 : std::string_view{config.model};
    if (model.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    const std::string_view voice_prompt =
        params.voice_prompt ? std::string_view{*params.voice_prompt}
                            : std::string_view{config.voice_prompt};
    const std::string_view voice =
        params.voice ? std::string_view{*params.voice} : std::string_view{config.voice};
    const std::string_view audio_format =
        (params.audio_format && !params.audio_format->empty())
            ? std::string_view{*params.audio_format}
            : (config.audio_format.empty() ? AudioFormat::PCM16
                                           : std::string_view{config.audio_format});
    const std::optional<bool> optimize_text_preview =
        params.optimize_text_preview ? params.optimize_text_preview : config.optimize_text_preview;

    JsonPtr root{cJSON_CreateObject()};
    if (!root) {
        return ESP_ERR_NO_MEM;
    }

    if (!cJSON_AddStringToObject(root.get(), "model", std::string{model}.c_str())) {
        return ESP_ERR_NO_MEM;
    }

    cJSON *messages = cJSON_AddArrayToObject(root.get(), "messages");
    if (!messages) {
        return ESP_ERR_NO_MEM;
    }

    // MiMo-V2.5-TTS-VoiceDesign: user role carries natural-language voice description
    if (!voice_prompt.empty()) {
        JsonPtr user_msg{cJSON_CreateObject()};
        if (!user_msg ||
            !cJSON_AddStringToObject(user_msg.get(), "role", "user") ||
            !cJSON_AddStringToObject(user_msg.get(), "content", std::string{voice_prompt}.c_str()) ||
            !cJSON_AddItemToArray(messages, user_msg.get())) {
            return ESP_ERR_NO_MEM;
        }
        (void)user_msg.release();
    }

    // Target text to synthesize goes into assistant role
    if (!text.empty()) {
        JsonPtr asst_msg{cJSON_CreateObject()};
        if (!asst_msg ||
            !cJSON_AddStringToObject(asst_msg.get(), "role", "assistant") ||
            !cJSON_AddStringToObject(asst_msg.get(), "content", std::string{text}.c_str()) ||
            !cJSON_AddItemToArray(messages, asst_msg.get())) {
            return ESP_ERR_NO_MEM;
        }
        (void)asst_msg.release();
    }

    cJSON *audio_obj = cJSON_AddObjectToObject(root.get(), "audio");
    if (!audio_obj) {
        return ESP_ERR_NO_MEM;
    }
    if (!cJSON_AddStringToObject(audio_obj, "format", std::string{audio_format}.c_str())) {
        return ESP_ERR_NO_MEM;
    }
    const bool is_voice_design_model =
        model.find("voicedesign") != std::string_view::npos ||
        model.find("VoiceDesign") != std::string_view::npos;
    if (!voice.empty() && !is_voice_design_model) {
        if (!cJSON_AddStringToObject(audio_obj, "voice", std::string{voice}.c_str())) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (optimize_text_preview && is_voice_design_model) {
        if (!cJSON_AddBoolToObject(audio_obj, "optimize_text_preview", *optimize_text_preview)) {
            return ESP_ERR_NO_MEM;
        }
    }

    if (!cJSON_AddBoolToObject(root.get(), "stream", stream)) {
        return ESP_ERR_NO_MEM;
    }

    if (const auto err = merge_custom_json(root.get(), params); err != ESP_OK) {
        return err;
    }

    CStringPtr printed{cJSON_PrintUnformatted(root.get())};
    if (!printed) {
        return ESP_ERR_NO_MEM;
    }
    out_body.assign(printed.get());
    return ESP_OK;
}

esp_err_t build_speech_request_body(const Config &config,
                                    std::string_view text,
                                    const Params &params,
                                    std::string &out_body)
{
    const std::string_view model =
        (params.model && !params.model->empty()) ? std::string_view{*params.model}
                                                 : std::string_view{config.model};
    const std::string_view voice =
        params.voice ? std::string_view{*params.voice} : std::string_view{config.voice};
    const std::string_view format =
        (params.audio_format && !params.audio_format->empty())
            ? std::string_view{*params.audio_format}
            : (config.audio_format.empty() ? AudioFormat::PCM
                                           : std::string_view{config.audio_format});

    if (model.empty() || text.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    JsonPtr root{cJSON_CreateObject()};
    if (!root) {
        return ESP_ERR_NO_MEM;
    }

    if (!cJSON_AddStringToObject(root.get(), "model", std::string{model}.c_str()) ||
        !cJSON_AddStringToObject(root.get(), "input", std::string{text}.c_str()) ||
        !cJSON_AddStringToObject(root.get(), "response_format", std::string{format}.c_str())) {
        return ESP_ERR_NO_MEM;
    }
    if (!voice.empty()) {
        if (!cJSON_AddStringToObject(root.get(), "voice", std::string{voice}.c_str())) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (params.speed) {
        if (!cJSON_AddNumberToObject(root.get(), "speed", static_cast<double>(*params.speed))) {
            return ESP_ERR_NO_MEM;
        }
    }

    if (const auto err = merge_custom_json(root.get(), params); err != ESP_OK) {
        return err;
    }

    CStringPtr printed{cJSON_PrintUnformatted(root.get())};
    if (!printed) {
        return ESP_ERR_NO_MEM;
    }
    out_body.assign(printed.get());
    return ESP_OK;
}

std::string extract_error_message(std::string_view body, int http_status)
{
    if (!body.empty()) {
        JsonPtr root{cJSON_ParseWithLength(body.data(), body.size())};
        if (root) {
            if (const auto msg = extract_error_from_json(root.get()); msg) {
                return *msg;
            }
        }
        const std::string_view trimmed = trim_ascii(body);
        if (!trimmed.empty()) {
            const size_t max_len = std::min<size_t>(trimmed.size(), 256U);
            return std::string{trimmed.substr(0, max_len)};
        }
    }

    std::array<char, 48> buf{};
    const int n = std::snprintf(buf.data(), buf.size(), "HTTP error %d", http_status);
    if (n > 0) {
        return std::string{buf.data(), std::min(static_cast<size_t>(n), buf.size() - 1U)};
    }
    return "HTTP error";
}

bool Base64StreamDecoder::decode(std::string_view b64, std::vector<uint8_t> &out_bytes)
{
    out_bytes.reserve(out_bytes.size() + (b64.size() * 3U) / 4U + 3U);

    for (const char raw_ch : b64) {
        const auto ch = static_cast<unsigned char>(raw_ch);
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            continue;
        }
        quantum_[quantum_len_++] = raw_ch;
        if (quantum_len_ < 4U) {
            continue;
        }
        quantum_len_ = 0;

        const int8_t v0 = b64_char_value(static_cast<unsigned char>(quantum_[0]));
        const int8_t v1 = b64_char_value(static_cast<unsigned char>(quantum_[1]));
        if (v0 < 0 || v1 < 0) {
            return false;
        }
        out_bytes.push_back(static_cast<uint8_t>((v0 << 2) | (v1 >> 4)));

        if (quantum_[2] == '=') {
            continue;
        }
        const int8_t v2 = b64_char_value(static_cast<unsigned char>(quantum_[2]));
        if (v2 < 0) {
            return false;
        }
        out_bytes.push_back(static_cast<uint8_t>(((v1 & 0x0F) << 4) | (v2 >> 2)));

        if (quantum_[3] == '=') {
            continue;
        }
        const int8_t v3 = b64_char_value(static_cast<unsigned char>(quantum_[3]));
        if (v3 < 0) {
            return false;
        }
        out_bytes.push_back(static_cast<uint8_t>(((v2 & 0x03) << 6) | v3));
    }

    return true;
}

esp_err_t parse_chat_completion_response(std::string_view body,
                                         int http_status,
                                         Response &out_response)
{
    out_response.http_status = http_status;
    JsonPtr root{cJSON_ParseWithLength(body.data(), body.size())};
    if (!root || !cJSON_IsObject(root.get())) {
        out_response.error_message = "Invalid JSON response from TTS server";
        return ESP_FAIL;
    }

    if (const auto err_msg = extract_error_from_json(root.get()); err_msg) {
        out_response.error_message = *err_msg;
        return ESP_FAIL;
    }

    if (const auto *usage_obj = cJSON_GetObjectItemCaseSensitive(root.get(), "usage"); usage_obj) {
        out_response.has_usage = parse_usage_obj(usage_obj, out_response.usage);
    }

    const cJSON *choices = cJSON_GetObjectItemCaseSensitive(root.get(), "choices");
    if (!cJSON_IsArray(choices) || cJSON_GetArraySize(choices) <= 0) {
        out_response.error_message = "Missing choices in TTS response";
        return ESP_FAIL;
    }

    const cJSON *choice0 = cJSON_GetArrayItem(choices, 0);
    if (!cJSON_IsObject(choice0)) {
        out_response.error_message = "Malformed choice in TTS response";
        return ESP_FAIL;
    }

    if (const auto *fr = cJSON_GetObjectItemCaseSensitive(choice0, "finish_reason");
        cJSON_IsString(fr) && fr->valuestring) {
        out_response.finish_reason = fr->valuestring;
    }

    const cJSON *msg = cJSON_GetObjectItemCaseSensitive(choice0, "message");
    if (!cJSON_IsObject(msg)) {
        out_response.error_message = "Missing message in TTS response";
        return ESP_FAIL;
    }

    if (const auto *content = cJSON_GetObjectItemCaseSensitive(msg, "content");
        cJSON_IsString(content) && content->valuestring) {
        out_response.transcript = content->valuestring;
    }

    const cJSON *audio_obj = cJSON_GetObjectItemCaseSensitive(msg, "audio");
    if (!cJSON_IsObject(audio_obj)) {
        out_response.error_message = "Missing message.audio in TTS response";
        return ESP_FAIL;
    }

    if (const auto *transcript = cJSON_GetObjectItemCaseSensitive(audio_obj, "transcript");
        cJSON_IsString(transcript) && transcript->valuestring && transcript->valuestring[0] != '\0') {
        out_response.transcript = transcript->valuestring;
    }

    const cJSON *data = cJSON_GetObjectItemCaseSensitive(audio_obj, "data");
    if (!cJSON_IsString(data) || !data->valuestring) {
        out_response.error_message = "Missing message.audio.data in TTS response";
        return ESP_FAIL;
    }

    Base64StreamDecoder decoder;
    out_response.audio.clear();
    if (!decoder.decode(data->valuestring, out_response.audio)) {
        out_response.error_message = "Failed to decode base64 audio payload";
        return ESP_FAIL;
    }

    return ESP_OK;
}

namespace {

constexpr size_t AUDIO_STREAM_FLUSH_BYTES = 1024;
constexpr size_t MAX_TRACKED_KEY_LEN = 16;

[[nodiscard]] bool is_json_ws(char c) noexcept
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

} // namespace

SseParser::SseParser(StreamCallback callback, size_t max_line_size)
    : callback_(std::move(callback))
    , max_line_size_(max_line_size > 0 ? max_line_size : DEFAULT_MAX_SSE_LINE_SIZE)
{
    decode_buf_.reserve(AUDIO_STREAM_FLUSH_BYTES + 256U);
}

bool SseParser::feed(std::string_view chunk)
{
    if (aborted_ || saw_error_ || saw_done_) {
        return false;
    }

    size_t pos = 0;
    while (pos < chunk.size()) {
        if (in_audio_data_) {
            if (audio_escape_) {
                const char esc = chunk[pos++];
                audio_escape_ = false;
                if (esc == '/' || esc == '\\' || esc == '"') {
                    if (!process_audio_data_chunk(std::string_view{&esc, 1U})) {
                        return false;
                    }
                }
                continue;
            }

            const size_t start = pos;
            while (pos < chunk.size() && chunk[pos] != '"' && chunk[pos] != '\\') {
                ++pos;
            }
            if (pos > start) {
                if (!process_audio_data_chunk(chunk.substr(start, pos - start))) {
                    return false;
                }
            }
            if (pos >= chunk.size()) {
                break;
            }

            if (chunk[pos] == '\\') {
                audio_escape_ = true;
                ++pos;
                continue;
            }

            // Encountered unescaped closing quote '"' for audio.data
            ++pos;
            in_audio_data_ = false;
            in_string_ = false;
            json_expect_ = JsonExpect::None;
            pending_key_.clear();
            b64_decoder_.reset();

            if (!flush_decoded_audio()) {
                return false;
            }

            if (line_buf_.size() + 1U > max_line_size_) {
                saw_error_ = true;
                error_message_ = "SSE line exceeds max_sse_line_size";
                StreamEvent ev{};
                ev.type = StreamEventType::Error;
                ev.error_message = error_message_;
                ev.http_status = http_status_;
                (void)emit_event(ev);
                return false;
            }
            line_buf_.push_back('"');
            continue;
        }

        const char c = chunk[pos++];
        if (c == '\n') {
            if (!line_buf_.empty() && line_buf_.back() == '\r') {
                line_buf_.pop_back();
            }
            const bool is_sse_meta =
                line_buf_.empty() ||
                line_buf_.front() == ':' ||
                line_buf_.starts_with("data:") ||
                line_buf_.starts_with("event:") ||
                line_buf_.starts_with("id:") ||
                line_buf_.starts_with("retry:");
            const bool keep_going = process_line(line_buf_);
            line_buf_.clear();
            if (saw_any_sse_data_ || is_sse_meta) {
                // Each SSE line is independent; reset inline JSON lexer state
                in_string_ = false;
                string_escape_ = false;
                brace_depth_ = 0;
                audio_obj_depth_ = -1;
                json_expect_ = JsonExpect::None;
                current_token_.clear();
                pending_key_.clear();
            }
            if (!keep_going) {
                return false;
            }
            continue;
        }

        if (!process_non_audio_char(c)) {
            return false;
        }
    }

    return true;
}

bool SseParser::process_non_audio_char(char c)
{
    if (line_buf_.size() + 1U > max_line_size_) {
        saw_error_ = true;
        error_message_ = "SSE line exceeds max_sse_line_size";
        StreamEvent ev{};
        ev.type = StreamEventType::Error;
        ev.error_message = error_message_;
        ev.http_status = http_status_;
        (void)emit_event(ev);
        return false;
    }
    line_buf_.push_back(c);

    if (in_string_) {
        if (string_escape_) {
            string_escape_ = false;
            return true;
        }
        if (c == '\\') {
            string_escape_ = true;
            return true;
        }
        if (c == '"') {
            in_string_ = false;
            if (json_expect_ == JsonExpect::None) {
                pending_key_ = current_token_;
                json_expect_ = JsonExpect::ColonAfterKey;
            } else {
                json_expect_ = JsonExpect::None;
                pending_key_.clear();
            }
            current_token_.clear();
            return true;
        }
        if (current_token_.size() < MAX_TRACKED_KEY_LEN) {
            current_token_.push_back(c);
        }
        return true;
    }

    if (is_json_ws(c)) {
        return true;
    }

    if (c == '"') {
        if (json_expect_ == JsonExpect::ValueAfterKey &&
            audio_obj_depth_ >= 0 &&
            brace_depth_ == audio_obj_depth_ &&
            pending_key_ == "data") {
            in_audio_data_ = true;
            audio_escape_ = false;
            saw_any_audio_ = true;
            return true;
        }
        in_string_ = true;
        string_escape_ = false;
        current_token_.clear();
        return true;
    }

    if (c == ':') {
        if (json_expect_ == JsonExpect::ColonAfterKey) {
            json_expect_ = JsonExpect::ValueAfterKey;
        } else {
            json_expect_ = JsonExpect::None;
            pending_key_.clear();
        }
        return true;
    }

    if (c == '{') {
        ++brace_depth_;
        if (json_expect_ == JsonExpect::ValueAfterKey && pending_key_ == "audio") {
            audio_obj_depth_ = brace_depth_;
        }
        json_expect_ = JsonExpect::None;
        pending_key_.clear();
        return true;
    }

    if (c == '}') {
        if (brace_depth_ == audio_obj_depth_) {
            audio_obj_depth_ = -1;
        }
        if (brace_depth_ > 0) {
            --brace_depth_;
        }
        json_expect_ = JsonExpect::None;
        pending_key_.clear();
        return true;
    }

    if (c == ',' || c == '[' || c == ']') {
        json_expect_ = JsonExpect::None;
        pending_key_.clear();
        return true;
    }

    if (json_expect_ == JsonExpect::ColonAfterKey) {
        json_expect_ = JsonExpect::None;
        pending_key_.clear();
    }
    return true;
}

bool SseParser::process_audio_data_chunk(std::string_view b64_slice)
{
    if (!b64_decoder_.decode(b64_slice, decode_buf_)) {
        saw_error_ = true;
        error_message_ = "Malformed base64 audio chunk in TTS stream";
        StreamEvent ev{};
        ev.type = StreamEventType::Error;
        ev.error_message = error_message_;
        ev.http_status = http_status_;
        (void)emit_event(ev);
        return false;
    }

    if (decode_buf_.size() >= AUDIO_STREAM_FLUSH_BYTES) {
        return flush_decoded_audio();
    }
    return true;
}

bool SseParser::flush_decoded_audio()
{
    if (decode_buf_.empty()) {
        return true;
    }
    StreamEvent ev{};
    ev.type = StreamEventType::Audio;
    ev.audio = std::span<const uint8_t>{decode_buf_.data(), decode_buf_.size()};
    ev.http_status = http_status_;
    const bool keep_going = emit_event(ev);
    decode_buf_.clear();
    return keep_going;
}

void SseParser::finish()
{
    if (aborted_ || saw_error_ || saw_done_) {
        return;
    }

    if (!flush_decoded_audio()) {
        return;
    }

    if (!line_buf_.empty()) {
        if (line_buf_.back() == '\r') {
            line_buf_.pop_back();
        }
        const bool keep_going = process_line(line_buf_);
        line_buf_.clear();
        if (!keep_going) {
            return;
        }
    }

    if (!event_data_.empty()) {
        const bool keep_going = process_data_payload(event_data_);
        event_data_.clear();
        if (!keep_going) {
            return;
        }
    }

    if (!fallback_json_.empty()) {
        const bool keep_going = process_data_payload(fallback_json_);
        fallback_json_.clear();
        if (!keep_going) {
            return;
        }
    }

    if ((saw_any_sse_data_ || saw_any_audio_) && !saw_done_ && !saw_error_ && !aborted_) {
        saw_done_ = true;
        StreamEvent ev{};
        ev.type = StreamEventType::Done;
        ev.finish_reason = last_finish_reason_;
        ev.http_status = http_status_;
        (void)emit_event(ev);
    }
}

bool SseParser::process_line(std::string_view line)
{
    if (line.empty()) {
        if (event_data_.empty()) {
            return true;
        }
        const bool keep_going = process_data_payload(event_data_);
        event_data_.clear();
        return keep_going;
    }

    if (line.front() == ':' || line.starts_with("event:") ||
        line.starts_with("id:") || line.starts_with("retry:")) {
        return true;
    }

    if (line.starts_with("data:")) {
        std::string_view value = line.substr(5U);
        if (!value.empty() && value.front() == ' ') {
            value.remove_prefix(1U);
        }
        const size_t extra = event_data_.empty() ? value.size() : (value.size() + 1U);
        if (event_data_.size() + extra > max_line_size_) {
            saw_error_ = true;
            error_message_ = "SSE event data exceeds max_sse_line_size";
            StreamEvent ev{};
            ev.type = StreamEventType::Error;
            ev.error_message = error_message_;
            ev.http_status = http_status_;
            (void)emit_event(ev);
            return false;
        }
        if (!event_data_.empty()) {
            event_data_.push_back('\n');
        }
        event_data_.append(value);
        saw_any_sse_data_ = true;
        return true;
    }

    // Non-SSE raw JSON fallback (audio.data was already stripped & streamed inline)
    if (!saw_any_sse_data_) {
        if (fallback_json_.size() + line.size() <= max_line_size_) {
            fallback_json_.append(line);
        }
    }
    return true;
}

bool SseParser::process_data_payload(std::string_view payload)
{
    const std::string_view trimmed = trim_ascii(payload);
    if (trimmed.empty()) {
        return true;
    }
    if (trimmed == "[DONE]") {
        saw_done_ = true;
        StreamEvent ev{};
        ev.type = StreamEventType::Done;
        ev.finish_reason = last_finish_reason_;
        ev.http_status = http_status_;
        return emit_event(ev);
    }

    JsonPtr root{cJSON_ParseWithLength(trimmed.data(), trimmed.size())};
    if (!root || !cJSON_IsObject(root.get())) {
        return true;
    }

    if (const auto err_msg = extract_error_from_json(root.get()); err_msg) {
        saw_error_ = true;
        error_message_ = *err_msg;
        StreamEvent ev{};
        ev.type = StreamEventType::Error;
        ev.error_message = error_message_;
        ev.http_status = http_status_;
        (void)emit_event(ev);
        return false;
    }

    if (const auto *choices = cJSON_GetObjectItemCaseSensitive(root.get(), "choices");
        cJSON_IsArray(choices) && cJSON_GetArraySize(choices) > 0) {
        if (const auto *choice0 = cJSON_GetArrayItem(choices, 0); cJSON_IsObject(choice0)) {
            if (const auto *fr = cJSON_GetObjectItemCaseSensitive(choice0, "finish_reason");
                cJSON_IsString(fr) && fr->valuestring && fr->valuestring[0] != '\0') {
                last_finish_reason_ = fr->valuestring;
            }

            const cJSON *delta = cJSON_GetObjectItemCaseSensitive(choice0, "delta");
            if (!cJSON_IsObject(delta)) {
                delta = cJSON_GetObjectItemCaseSensitive(choice0, "message");
            }

            if (cJSON_IsObject(delta)) {
                if (const auto *content = cJSON_GetObjectItemCaseSensitive(delta, "content");
                    cJSON_IsString(content) && content->valuestring && content->valuestring[0] != '\0') {
                    StreamEvent ev{};
                    ev.type = StreamEventType::Transcript;
                    ev.transcript = content->valuestring;
                    ev.http_status = http_status_;
                    if (!emit_event(ev)) {
                        return false;
                    }
                }

                if (const auto *audio = cJSON_GetObjectItemCaseSensitive(delta, "audio");
                    cJSON_IsObject(audio)) {
                    if (const auto *transcript =
                            cJSON_GetObjectItemCaseSensitive(audio, "transcript");
                        cJSON_IsString(transcript) && transcript->valuestring &&
                        transcript->valuestring[0] != '\0') {
                        StreamEvent ev{};
                        ev.type = StreamEventType::Transcript;
                        ev.transcript = transcript->valuestring;
                        ev.http_status = http_status_;
                        if (!emit_event(ev)) {
                            return false;
                        }
                    }

                    // Fallback if audio.data was somehow not stripped inline
                    if (const auto *data = cJSON_GetObjectItemCaseSensitive(audio, "data");
                        cJSON_IsString(data) && data->valuestring && data->valuestring[0] != '\0') {
                        if (!process_audio_data_chunk(data->valuestring) || !flush_decoded_audio()) {
                            return false;
                        }
                    }
                }
            }
        }
    }

    if (const auto *usage_obj = cJSON_GetObjectItemCaseSensitive(root.get(), "usage"); usage_obj) {
        Usage usage{};
        if (parse_usage_obj(usage_obj, usage)) {
            StreamEvent ev{};
            ev.type = StreamEventType::Usage;
            ev.usage = usage;
            ev.has_usage = true;
            ev.http_status = http_status_;
            if (!emit_event(ev)) {
                return false;
            }
        }
    }

    return true;
}

bool SseParser::emit_event(const StreamEvent &event)
{
    if (!callback_) {
        return true;
    }
    if (!callback_(event)) {
        aborted_ = true;
        return false;
    }
    return true;
}

} // namespace TTS::Detail
