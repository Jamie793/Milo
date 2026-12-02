#include "stt_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <vector>

#include "cJSON.h"

namespace STT::Detail {

namespace {

constexpr std::string_view MULTIPART_BOUNDARY = "----MiloSTTFormBoundary7MA4YWxkTrZu0gW";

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

constexpr std::string_view AUDIO_DATA_PLACEHOLDER = "__MILO_STT_AUDIO_BASE64__";

constexpr std::array<char, 64> BASE64_TABLE = {
    'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M', 'N', 'O', 'P',
    'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z', 'a', 'b', 'c', 'd', 'e', 'f',
    'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n', 'o', 'p', 'q', 'r', 's', 't', 'u', 'v',
    'w', 'x', 'y', 'z', '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '+', '/',
};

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

[[nodiscard]] std::string infer_audio_format(std::string_view filename,
                                             std::string_view content_type)
{
    if (const size_t dot = filename.rfind('.');
        dot != std::string_view::npos && dot + 1 < filename.size()) {
        std::string ext;
        for (const char c : filename.substr(dot + 1)) {
            if (std::isalnum(static_cast<unsigned char>(c))) {
                ext.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            }
        }
        if (!ext.empty()) {
            return ext;
        }
    }

    if (content_type.find("mpeg") != std::string_view::npos ||
        content_type.find("mp3") != std::string_view::npos) {
        return "mp3";
    }
    if (content_type.find("ogg") != std::string_view::npos) {
        return "ogg";
    }
    if (content_type.find("flac") != std::string_view::npos) {
        return "flac";
    }
    return "wav";
}

void write_u16_le(uint8_t *dst, uint16_t val) noexcept
{
    dst[0] = static_cast<uint8_t>(val & 0xFFU);
    dst[1] = static_cast<uint8_t>((val >> 8U) & 0xFFU);
}

void write_u32_le(uint8_t *dst, uint32_t val) noexcept
{
    dst[0] = static_cast<uint8_t>(val & 0xFFU);
    dst[1] = static_cast<uint8_t>((val >> 8U) & 0xFFU);
    dst[2] = static_cast<uint8_t>((val >> 16U) & 0xFFU);
    dst[3] = static_cast<uint8_t>((val >> 24U) & 0xFFU);
}

[[nodiscard]] std::string format_double(double value)
{
    std::array<char, 48> buf{};
    const int n = std::snprintf(buf.data(), buf.size(), "%.6g", value);
    if (n <= 0) {
        return "0";
    }
    const size_t len = std::min(static_cast<size_t>(n), buf.size() - 1);
    return std::string{buf.data(), len};
}

[[nodiscard]] std::string format_int64(int64_t value)
{
    std::array<char, 32> buf{};
    const int n = std::snprintf(buf.data(), buf.size(), "%lld", static_cast<long long>(value));
    if (n <= 0) {
        return "0";
    }
    const size_t len = std::min(static_cast<size_t>(n), buf.size() - 1);
    return std::string{buf.data(), len};
}

[[nodiscard]] std::string param_value_to_string(const ParamValue &val)
{
    return std::visit(
        Overloaded{
            [](bool b) -> std::string { return b ? "true" : "false"; },
            [](int64_t n) -> std::string { return format_int64(n); },
            [](double d) -> std::string { return format_double(d); },
            [](const std::string &s) -> std::string { return s; },
        },
        val.storage());
}

[[nodiscard]] bool has_crlf(std::string_view s) noexcept
{
    return s.find('\r') != std::string_view::npos || s.find('\n') != std::string_view::npos;
}

[[nodiscard]] std::string sanitize_header_token(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        if (c == '\r' || c == '\n' || c == '"') {
            continue;
        }
        out.push_back(c);
    }
    return out;
}

void append_form_field(std::string &out,
                       std::string_view boundary,
                       std::string_view name,
                       std::string_view value)
{
    out.append("--");
    out.append(boundary);
    out.append("\r\nContent-Disposition: form-data; name=\"");
    out.append(sanitize_header_token(name));
    out.append("\"\r\n\r\n");
    out.append(value);
    out.append("\r\n");
}

[[nodiscard]] esp_err_t merge_params(const Params &params,
                                     std::map<std::string, std::string> &fields,
                                     std::vector<std::string> &granularities)
{
    if (params.language && !params.language->empty()) {
        fields["language"] = *params.language;
    }
    if (params.prompt && !params.prompt->empty()) {
        fields["prompt"] = *params.prompt;
    }
    if (params.response_format && !params.response_format->empty()) {
        fields["response_format"] = *params.response_format;
    }
    if (params.temperature) {
        fields["temperature"] = format_double(static_cast<double>(*params.temperature));
    }
    if (!params.timestamp_granularities.empty()) {
        granularities = params.timestamp_granularities;
    }

    for (const auto &[key, val] : params.custom) {
        if (key.empty() || has_crlf(key)) {
            return ESP_ERR_INVALID_ARG;
        }
        fields[key] = param_value_to_string(val);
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

    if (const auto *type = cJSON_GetObjectItemCaseSensitive(usage_obj, "type");
        cJSON_IsString(type) && type->valuestring) {
        out_usage.type = type->valuestring;
        found = true;
    }
    if (const auto *seconds = cJSON_GetObjectItemCaseSensitive(usage_obj, "seconds");
        cJSON_IsNumber(seconds)) {
        out_usage.seconds = seconds->valuedouble;
        found = true;
    }
    if (const auto *input = cJSON_GetObjectItemCaseSensitive(usage_obj, "input_tokens");
        cJSON_IsNumber(input)) {
        out_usage.input_tokens = input->valueint;
        found = true;
    } else if (const auto *prompt = cJSON_GetObjectItemCaseSensitive(usage_obj, "prompt_tokens");
               cJSON_IsNumber(prompt)) {
        out_usage.input_tokens = prompt->valueint;
        found = true;
    }
    if (const auto *output = cJSON_GetObjectItemCaseSensitive(usage_obj, "output_tokens");
        cJSON_IsNumber(output)) {
        out_usage.output_tokens = output->valueint;
        found = true;
    } else if (const auto *completion = cJSON_GetObjectItemCaseSensitive(usage_obj, "completion_tokens");
               cJSON_IsNumber(completion)) {
        out_usage.output_tokens = completion->valueint;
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

    if (const auto *detail = cJSON_GetObjectItemCaseSensitive(root, "detail");
        cJSON_IsString(detail) && detail->valuestring && detail->valuestring[0] != '\0') {
        return std::string{detail->valuestring};
    }

    if (const auto *msg = cJSON_GetObjectItemCaseSensitive(root, "message");
        cJSON_IsString(msg) && msg->valuestring && msg->valuestring[0] != '\0') {
        return std::string{msg->valuestring};
    }
    return std::nullopt;
}

[[nodiscard]] bool is_plain_text_format(std::string_view fmt) noexcept
{
    return fmt == ResponseFormat::TEXT || fmt == ResponseFormat::SRT || fmt == ResponseFormat::VTT;
}

} // namespace

size_t base64_encode(std::span<const uint8_t> input, std::span<char> output) noexcept
{
    const size_t needed = base64_encoded_size(input.size());
    if (output.size() < needed) {
        return 0;
    }

    size_t i = 0;
    size_t o = 0;
    while (i + 3 <= input.size()) {
        const uint32_t triple = (static_cast<uint32_t>(input[i]) << 16U) |
                                (static_cast<uint32_t>(input[i + 1]) << 8U) |
                                static_cast<uint32_t>(input[i + 2]);
        output[o++] = BASE64_TABLE[(triple >> 18U) & 0x3FU];
        output[o++] = BASE64_TABLE[(triple >> 12U) & 0x3FU];
        output[o++] = BASE64_TABLE[(triple >> 6U) & 0x3FU];
        output[o++] = BASE64_TABLE[triple & 0x3FU];
        i += 3;
    }

    const size_t rem = input.size() - i;
    if (rem == 1) {
        const uint32_t triple = static_cast<uint32_t>(input[i]) << 16U;
        output[o++] = BASE64_TABLE[(triple >> 18U) & 0x3FU];
        output[o++] = BASE64_TABLE[(triple >> 12U) & 0x3FU];
        output[o++] = '=';
        output[o++] = '=';
    } else if (rem == 2) {
        const uint32_t triple = (static_cast<uint32_t>(input[i]) << 16U) |
                                (static_cast<uint32_t>(input[i + 1]) << 8U);
        output[o++] = BASE64_TABLE[(triple >> 18U) & 0x3FU];
        output[o++] = BASE64_TABLE[(triple >> 12U) & 0x3FU];
        output[o++] = BASE64_TABLE[(triple >> 6U) & 0x3FU];
        output[o++] = '=';
    }

    return o;
}

std::string build_endpoint_url(std::string_view base_url,
                               std::string_view endpoint_path,
                               ApiMode api_mode)
{
    while (!base_url.empty() && base_url.back() == '/') {
        base_url.remove_suffix(1);
    }
    if (base_url.empty()) {
        return {};
    }

    const std::string_view default_path =
        (api_mode == ApiMode::ChatCompletions) ? DEFAULT_CHAT_ENDPOINT_PATH : DEFAULT_ENDPOINT_PATH;
    std::string_view path = endpoint_path.empty() ? default_path : endpoint_path;
    while (!path.empty() && path.front() == '/') {
        path.remove_prefix(1);
    }
    while (!path.empty() && path.back() == '/') {
        path.remove_suffix(1);
    }
    if (path.empty()) {
        return std::string{base_url};
    }

    // Avoid duplicating endpoint path if base_url already ends with "/<path>"
    if (base_url.size() > path.size() &&
        base_url[base_url.size() - path.size() - 1] == '/' &&
        base_url.ends_with(path)) {
        return std::string{base_url};
    }

    std::string url;
    url.reserve(base_url.size() + 1 + path.size());
    url.append(base_url);
    url.push_back('/');
    url.append(path);
    return url;
}

esp_err_t build_wav_header(const PcmFormat &format,
                           size_t pcm_byte_size,
                           std::array<uint8_t, WAV_HEADER_SIZE> &out_header)
{
    if (format.sample_rate == 0 || format.channels == 0 ||
        (format.bits_per_sample != 8 && format.bits_per_sample != 16 &&
         format.bits_per_sample != 24 && format.bits_per_sample != 32)) {
        return ESP_ERR_INVALID_ARG;
    }

    if (pcm_byte_size > std::numeric_limits<uint32_t>::max() - 36U) {
        return ESP_ERR_INVALID_SIZE;
    }

    const uint32_t data_size = static_cast<uint32_t>(pcm_byte_size);
    const uint32_t riff_chunk_size = 36U + data_size;
    const uint16_t block_align = static_cast<uint16_t>(format.channels * (format.bits_per_sample / 8U));
    const uint32_t byte_rate = format.sample_rate * block_align;

    out_header = {};
    // "RIFF"
    out_header[0] = 'R';
    out_header[1] = 'I';
    out_header[2] = 'F';
    out_header[3] = 'F';
    write_u32_le(&out_header[4], riff_chunk_size);
    // "WAVE"
    out_header[8] = 'W';
    out_header[9] = 'A';
    out_header[10] = 'V';
    out_header[11] = 'E';
    // "fmt "
    out_header[12] = 'f';
    out_header[13] = 'm';
    out_header[14] = 't';
    out_header[15] = ' ';
    write_u32_le(&out_header[16], 16U); // PCM fmt subchunk size
    write_u16_le(&out_header[20], 1U);  // AudioFormat = 1 (PCM)
    write_u16_le(&out_header[22], format.channels);
    write_u32_le(&out_header[24], format.sample_rate);
    write_u32_le(&out_header[28], byte_rate);
    write_u16_le(&out_header[32], block_align);
    write_u16_le(&out_header[34], format.bits_per_sample);
    // "data"
    out_header[36] = 'd';
    out_header[37] = 'a';
    out_header[38] = 't';
    out_header[39] = 'a';
    write_u32_le(&out_header[40], data_size);

    return ESP_OK;
}

esp_err_t build_multipart_envelope(std::string_view default_model,
                                   const std::optional<Params> &default_params,
                                   const std::optional<Params> &request_params,
                                   std::string_view filename,
                                   std::string_view content_type,
                                   bool stream,
                                   MultipartEnvelope &out_envelope)
{
    out_envelope = MultipartEnvelope{};

    std::string_view model = default_model;
    if (default_params && default_params->model && !default_params->model->empty()) {
        model = *default_params->model;
    }
    if (request_params && request_params->model && !request_params->model->empty()) {
        model = *request_params->model;
    }
    if (model.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    std::map<std::string, std::string> fields;
    std::vector<std::string> granularities;

    if (default_params) {
        if (const auto err = merge_params(*default_params, fields, granularities); err != ESP_OK) {
            return err;
        }
    }
    if (request_params) {
        if (const auto err = merge_params(*request_params, fields, granularities); err != ESP_OK) {
            return err;
        }
    }

    // Ensure model and stream mode match the API being invoked
    fields["model"] = std::string{model};
    if (stream) {
        fields["stream"] = "true";
    } else {
        fields.erase("stream");
    }

    const std::string safe_filename =
        sanitize_header_token(filename.empty() ? DEFAULT_FILENAME : filename);
    const std::string safe_content_type =
        sanitize_header_token(content_type.empty() ? DEFAULT_CONTENT_TYPE : content_type);

    out_envelope.boundary = std::string{MULTIPART_BOUNDARY};
    out_envelope.prefix.reserve(512);

    for (const auto &[key, val] : fields) {
        append_form_field(out_envelope.prefix, out_envelope.boundary, key, val);
    }

    for (const auto &g : granularities) {
        if (!g.empty()) {
            append_form_field(out_envelope.prefix, out_envelope.boundary, "timestamp_granularities[]", g);
        }
    }

    // File part header (audio bytes are streamed right after prefix)
    out_envelope.prefix.append("--");
    out_envelope.prefix.append(out_envelope.boundary);
    out_envelope.prefix.append("\r\nContent-Disposition: form-data; name=\"file\"; filename=\"");
    out_envelope.prefix.append(safe_filename.empty() ? std::string{DEFAULT_FILENAME} : safe_filename);
    out_envelope.prefix.append("\"\r\nContent-Type: ");
    out_envelope.prefix.append(safe_content_type.empty() ? std::string{DEFAULT_CONTENT_TYPE} : safe_content_type);
    out_envelope.prefix.append("\r\n\r\n");

    out_envelope.suffix.reserve(out_envelope.boundary.size() + 8);
    out_envelope.suffix.append("\r\n--");
    out_envelope.suffix.append(out_envelope.boundary);
    out_envelope.suffix.append("--\r\n");

    return ESP_OK;
}

esp_err_t build_chat_audio_envelope(std::string_view default_model,
                                    const std::optional<Params> &default_params,
                                    const std::optional<Params> &request_params,
                                    std::string_view filename,
                                    std::string_view content_type,
                                    bool stream,
                                    ChatAudioEnvelope &out_envelope)
{
    out_envelope = ChatAudioEnvelope{};

    std::string_view model = default_model;
    if (default_params && default_params->model && !default_params->model->empty()) {
        model = *default_params->model;
    }
    if (request_params && request_params->model && !request_params->model->empty()) {
        model = *request_params->model;
    }
    if (model.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    std::string_view language;
    if (default_params && default_params->language && !default_params->language->empty()) {
        language = *default_params->language;
    }
    if (request_params && request_params->language && !request_params->language->empty()) {
        language = *request_params->language;
    }

    std::string_view prompt;
    if (default_params && default_params->prompt && !default_params->prompt->empty()) {
        prompt = *default_params->prompt;
    }
    if (request_params && request_params->prompt && !request_params->prompt->empty()) {
        prompt = *request_params->prompt;
    }

    std::optional<float> temperature;
    if (default_params && default_params->temperature) {
        temperature = *default_params->temperature;
    }
    if (request_params && request_params->temperature) {
        temperature = *request_params->temperature;
    }

    const std::string_view mime = content_type.empty() ? DEFAULT_CONTENT_TYPE : content_type;
    const std::string format = infer_audio_format(filename, mime);

    std::string data_url;
    data_url.reserve(5 + mime.size() + 8 + AUDIO_DATA_PLACEHOLDER.size());
    data_url.append("data:");
    data_url.append(mime);
    data_url.append(";base64,");
    data_url.append(AUDIO_DATA_PLACEHOLDER);

    JsonPtr root{cJSON_CreateObject()};
    if (!root || !cJSON_AddStringToObject(root.get(), "model", std::string{model}.c_str())) {
        return ESP_ERR_NO_MEM;
    }

    cJSON *messages_arr = cJSON_AddArrayToObject(root.get(), "messages");
    if (!messages_arr) {
        return ESP_ERR_NO_MEM;
    }

    JsonPtr user_msg{cJSON_CreateObject()};
    if (!user_msg || !cJSON_AddStringToObject(user_msg.get(), "role", "user")) {
        return ESP_ERR_NO_MEM;
    }
    cJSON *content_arr = cJSON_AddArrayToObject(user_msg.get(), "content");
    if (!content_arr) {
        return ESP_ERR_NO_MEM;
    }

    JsonPtr audio_part{cJSON_CreateObject()};
    JsonPtr input_audio{cJSON_CreateObject()};
    if (!audio_part || !input_audio ||
        !cJSON_AddStringToObject(audio_part.get(), "type", "input_audio") ||
        !cJSON_AddStringToObject(input_audio.get(), "data", data_url.c_str()) ||
        !cJSON_AddStringToObject(input_audio.get(), "format", format.c_str())) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddItemToObject(audio_part.get(), "input_audio", input_audio.release());
    cJSON_AddItemToArray(content_arr, audio_part.release());

    if (!prompt.empty()) {
        JsonPtr text_part{cJSON_CreateObject()};
        if (!text_part ||
            !cJSON_AddStringToObject(text_part.get(), "type", "text") ||
            !cJSON_AddStringToObject(text_part.get(), "text", std::string{prompt}.c_str())) {
            return ESP_ERR_NO_MEM;
        }
        cJSON_AddItemToArray(content_arr, text_part.release());
    }

    cJSON_AddItemToArray(messages_arr, user_msg.release());

    if (!language.empty()) {
        JsonPtr asr_options{cJSON_CreateObject()};
        if (!asr_options ||
            !cJSON_AddStringToObject(asr_options.get(), "language", std::string{language}.c_str())) {
            return ESP_ERR_NO_MEM;
        }
        cJSON_AddItemToObject(root.get(), "asr_options", asr_options.release());
    }

    if (temperature) {
        if (!json_set_item(root.get(), "temperature",
                           cJSON_CreateNumber(static_cast<double>(*temperature)))) {
            return ESP_ERR_NO_MEM;
        }
    }

    auto apply_custom = [&root](const Params &params) -> esp_err_t {
        for (const auto &[key, val] : params.custom) {
            if (key.empty()) {
                return ESP_ERR_INVALID_ARG;
            }
            cJSON *item = std::visit(
                Overloaded{
                    [](bool b) -> cJSON * { return cJSON_CreateBool(b); },
                    [](int64_t n) -> cJSON * { return cJSON_CreateNumber(static_cast<double>(n)); },
                    [](double d) -> cJSON * { return cJSON_CreateNumber(d); },
                    [](const std::string &s) -> cJSON * { return cJSON_CreateString(s.c_str()); },
                },
                val.storage());
            if (!item || !json_set_item(root.get(), key.c_str(), item)) {
                return ESP_ERR_NO_MEM;
            }
        }
        return ESP_OK;
    };

    if (default_params) {
        if (const auto err = apply_custom(*default_params); err != ESP_OK) {
            return err;
        }
    }
    if (request_params) {
        if (const auto err = apply_custom(*request_params); err != ESP_OK) {
            return err;
        }
    }

    if (!json_set_item(root.get(), "stream", cJSON_CreateBool(stream))) {
        return ESP_ERR_NO_MEM;
    }

    CStringPtr printed{cJSON_PrintUnformatted(root.get())};
    if (!printed) {
        return ESP_ERR_NO_MEM;
    }

    const std::string_view json_view{printed.get()};
    const size_t pos = json_view.find(AUDIO_DATA_PLACEHOLDER);
    if (pos == std::string_view::npos) {
        return ESP_FAIL;
    }

    out_envelope.prefix.assign(json_view.substr(0, pos));
    out_envelope.suffix.assign(json_view.substr(pos + AUDIO_DATA_PLACEHOLDER.size()));
    return ESP_OK;
}

std::string extract_error_message(std::string_view body)
{
    if (body.empty()) {
        return "HTTP request failed";
    }

    if (JsonPtr root{cJSON_ParseWithLength(body.data(), body.size())}; root) {
        if (auto msg = extract_error_from_json(root.get()); msg) {
            return *msg;
        }
    }

    while (!body.empty() && std::isspace(static_cast<unsigned char>(body.front()))) {
        body.remove_prefix(1);
    }
    while (!body.empty() && std::isspace(static_cast<unsigned char>(body.back()))) {
        body.remove_suffix(1);
    }
    if (body.empty()) {
        return "HTTP request failed";
    }
    if (body.size() > 512) {
        body = body.substr(0, 512);
    }
    return std::string{body};
}

esp_err_t parse_transcribe_response(std::string_view body,
                                    std::string_view response_format,
                                    Response &out_response)
{
    if (is_plain_text_format(response_format)) {
        out_response.text.assign(body.data(), body.size());
        return ESP_OK;
    }

    if (body.empty()) {
        out_response.error_message = "Empty response body";
        return ESP_ERR_INVALID_RESPONSE;
    }

    JsonPtr root{cJSON_ParseWithLength(body.data(), body.size())};
    if (!root || !cJSON_IsObject(root.get())) {
        out_response.error_message = "Failed to parse JSON response";
        return ESP_ERR_INVALID_RESPONSE;
    }

    if (auto api_err = extract_error_from_json(root.get()); api_err) {
        out_response.error_message = std::move(*api_err);
        return ESP_FAIL;
    }

    if (const auto *text = cJSON_GetObjectItemCaseSensitive(root.get(), "text");
        cJSON_IsString(text) && text->valuestring) {
        out_response.text = text->valuestring;
    } else if (const auto *choices = cJSON_GetObjectItemCaseSensitive(root.get(), "choices");
               cJSON_IsArray(choices) && cJSON_GetArraySize(choices) > 0) {
        if (const auto *choice0 = cJSON_GetArrayItem(choices, 0); cJSON_IsObject(choice0)) {
            if (const auto *msg = cJSON_GetObjectItemCaseSensitive(choice0, "message");
                cJSON_IsObject(msg)) {
                if (const auto *content = cJSON_GetObjectItemCaseSensitive(msg, "content");
                    cJSON_IsString(content) && content->valuestring) {
                    out_response.text = content->valuestring;
                }
            }
        }
    }

    if (const auto *language = cJSON_GetObjectItemCaseSensitive(root.get(), "language");
        cJSON_IsString(language) && language->valuestring) {
        out_response.language = language->valuestring;
    }

    if (const auto *duration = cJSON_GetObjectItemCaseSensitive(root.get(), "duration");
        cJSON_IsNumber(duration)) {
        out_response.duration = duration->valuedouble;
    }

    if (const auto *usage_obj = cJSON_GetObjectItemCaseSensitive(root.get(), "usage");
        parse_usage_obj(usage_obj, out_response.usage)) {
        out_response.has_usage = true;
    }

    return ESP_OK;
}

SseParser::SseParser(size_t max_line_size, StreamCallback callback)
    : max_line_size_(max_line_size > 0 ? max_line_size : DEFAULT_MAX_SSE_LINE_SIZE),
      callback_(std::move(callback))
{
    line_buf_.reserve(256);
}

bool SseParser::emit(const StreamEvent &event)
{
    if (!callback_ || aborted_) {
        return false;
    }
    if (!callback_(event)) {
        aborted_ = true;
        return false;
    }
    return true;
}

void SseParser::emit_error(std::string_view message)
{
    has_error_ = true;
    emit(StreamEvent{
        .type = StreamEventType::Error,
        .delta = message.empty() ? std::string_view{"Stream error"} : message,
        .usage = usage_,
        .has_usage = has_usage_,
        .http_status = http_status_,
    });
}

void SseParser::emit_done()
{
    if (done_emitted_ || aborted_ || has_error_) {
        return;
    }
    done_emitted_ = true;
    emit(StreamEvent{
        .type = StreamEventType::Done,
        .delta = {},
        .usage = usage_,
        .has_usage = has_usage_,
        .http_status = http_status_,
    });
}

void SseParser::handle_json_payload(std::string_view json_str)
{
    JsonPtr root{cJSON_ParseWithLength(json_str.data(), json_str.size())};
    if (!root || !cJSON_IsObject(root.get())) {
        return;
    }

    if (auto api_err = extract_error_from_json(root.get()); api_err) {
        emit_error(*api_err);
        return;
    }

    if (const auto *usage_obj = cJSON_GetObjectItemCaseSensitive(root.get(), "usage");
        parse_usage_obj(usage_obj, usage_)) {
        has_usage_ = true;
        if (!emit(StreamEvent{
                .type = StreamEventType::Usage,
                .delta = {},
                .usage = usage_,
                .has_usage = true,
                .http_status = http_status_,
            })) {
            return;
        }
    }

    std::string_view event_type;
    if (const auto *type = cJSON_GetObjectItemCaseSensitive(root.get(), "type");
        cJSON_IsString(type) && type->valuestring) {
        event_type = type->valuestring;
    }

    if (event_type == "transcript.text.delta" || event_type.empty()) {
        if (const auto *delta = cJSON_GetObjectItemCaseSensitive(root.get(), "delta");
            cJSON_IsString(delta) && delta->valuestring && delta->valuestring[0] != '\0') {
            seen_delta_ = true;
            if (!emit(StreamEvent{
                    .type = StreamEventType::Delta,
                    .delta = delta->valuestring,
                    .usage = usage_,
                    .has_usage = has_usage_,
                    .http_status = http_status_,
                })) {
                return;
            }
            return;
        }
    }

    // OpenAI Chat Completions SSE format (choices[0].delta.content)
    if (const auto *choices = cJSON_GetObjectItemCaseSensitive(root.get(), "choices");
        cJSON_IsArray(choices) && cJSON_GetArraySize(choices) > 0) {
        if (const auto *choice0 = cJSON_GetArrayItem(choices, 0); cJSON_IsObject(choice0)) {
            if (const auto *delta_obj = cJSON_GetObjectItemCaseSensitive(choice0, "delta");
                cJSON_IsObject(delta_obj)) {
                if (const auto *content = cJSON_GetObjectItemCaseSensitive(delta_obj, "content");
                    cJSON_IsString(content) && content->valuestring && content->valuestring[0] != '\0') {
                    seen_delta_ = true;
                    if (!emit(StreamEvent{
                            .type = StreamEventType::Delta,
                            .delta = content->valuestring,
                            .usage = usage_,
                            .has_usage = has_usage_,
                            .http_status = http_status_,
                        })) {
                        return;
                    }
                    return;
                }
            }
        }
    }

    if (event_type == "transcript.text.done") {
        if (!seen_delta_) {
            if (const auto *text = cJSON_GetObjectItemCaseSensitive(root.get(), "text");
                cJSON_IsString(text) && text->valuestring && text->valuestring[0] != '\0') {
                seen_delta_ = true;
                if (!emit(StreamEvent{
                        .type = StreamEventType::Delta,
                        .delta = text->valuestring,
                        .usage = usage_,
                        .has_usage = has_usage_,
                        .http_status = http_status_,
                    })) {
                    return;
                }
            }
        }
        emit_done();
        return;
    }

    // Fallback for gateways returning a single {"text": "..."} SSE payload
    if (!seen_delta_) {
        if (const auto *text = cJSON_GetObjectItemCaseSensitive(root.get(), "text");
            cJSON_IsString(text) && text->valuestring && text->valuestring[0] != '\0') {
            seen_delta_ = true;
            if (!emit(StreamEvent{
                    .type = StreamEventType::Delta,
                    .delta = text->valuestring,
                    .usage = usage_,
                    .has_usage = has_usage_,
                    .http_status = http_status_,
                })) {
                return;
            }
        }
    }
}

void SseParser::process_line(std::string_view line)
{
    while (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    if (line.empty() || line.front() == ':') {
        return;
    }

    if (line.starts_with("data:")) {
        seen_data_event_ = true;
        std::string_view payload = line.substr(5);
        if (payload.starts_with(' ')) {
            payload.remove_prefix(1);
        }

        std::string_view trimmed = payload;
        while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) {
            trimmed.remove_suffix(1);
        }
        if (trimmed.empty()) {
            return;
        }
        if (trimmed == "[DONE]") {
            emit_done();
            return;
        }

        handle_json_payload(payload);
        return;
    }

    // Fallback: some gateways return raw JSON error body with HTTP 200 instead of SSE
    if (!seen_data_event_ && line.starts_with('{')) {
        if (JsonPtr root{cJSON_ParseWithLength(line.data(), line.size())}; root) {
            if (auto api_err = extract_error_from_json(root.get()); api_err) {
                emit_error(*api_err);
            }
        }
    }
}

bool SseParser::feed(std::string_view data)
{
    if (data.empty()) {
        return true;
    }
    if (aborted_ || done_emitted_ || has_error_) {
        return false;
    }

    size_t pos = 0;
    while (pos < data.size()) {
        if (aborted_ || done_emitted_ || has_error_) {
            return false;
        }

        const size_t nl = data.find('\n', pos);
        if (nl == std::string_view::npos) {
            const std::string_view rem = data.substr(pos);
            if (line_buf_.size() + rem.size() > max_line_size_) {
                emit_error("SSE line exceeds max_sse_line_size");
                return false;
            }
            line_buf_.append(rem);
            break;
        }

        const std::string_view seg = data.substr(pos, nl - pos);
        if (line_buf_.size() + seg.size() > max_line_size_) {
            emit_error("SSE line exceeds max_sse_line_size");
            return false;
        }
        line_buf_.append(seg);
        process_line(line_buf_);
        line_buf_.clear();
        pos = nl + 1;
    }

    return !(aborted_ || has_error_);
}

void SseParser::finish()
{
    if (!aborted_ && !has_error_ && !done_emitted_ && !line_buf_.empty()) {
        process_line(line_buf_);
        line_buf_.clear();
    }
    emit_done();
}

} // namespace STT::Detail
