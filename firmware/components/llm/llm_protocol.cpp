#include "llm_internal.hpp"

#include <cctype>
#include <cstdlib>
#include <memory>
#include <type_traits>

#include "cJSON.h"

namespace LLM::Detail {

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
    }
    if (const auto *completion = cJSON_GetObjectItemCaseSensitive(usage_obj, "completion_tokens");
        cJSON_IsNumber(completion)) {
        out_usage.completion_tokens = completion->valueint;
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

[[nodiscard]] esp_err_t apply_params_to_json(cJSON *root, const Params &params)
{
    if (params.temperature) {
        if (!json_set_item(root, "temperature",
                           cJSON_CreateNumber(static_cast<double>(*params.temperature)))) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (params.top_p) {
        if (!json_set_item(root, "top_p",
                           cJSON_CreateNumber(static_cast<double>(*params.top_p)))) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (params.max_tokens) {
        if (!json_set_item(root, "max_tokens",
                           cJSON_CreateNumber(static_cast<double>(*params.max_tokens)))) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (params.presence_penalty) {
        if (!json_set_item(root, "presence_penalty",
                           cJSON_CreateNumber(static_cast<double>(*params.presence_penalty)))) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (params.frequency_penalty) {
        if (!json_set_item(root, "frequency_penalty",
                           cJSON_CreateNumber(static_cast<double>(*params.frequency_penalty)))) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (params.seed) {
        if (!json_set_item(root, "seed",
                           cJSON_CreateNumber(static_cast<double>(*params.seed)))) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (!params.stop.empty()) {
        JsonPtr stop_arr{cJSON_CreateArray()};
        if (!stop_arr) {
            return ESP_ERR_NO_MEM;
        }
        for (const auto &s : params.stop) {
            cJSON *item = cJSON_CreateString(s.c_str());
            if (!item) {
                return ESP_ERR_NO_MEM;
            }
            cJSON_AddItemToArray(stop_arr.get(), item);
        }
        if (!json_set_item(root, "stop", stop_arr.release())) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (params.user && !params.user->empty()) {
        if (!json_set_item(root, "user", cJSON_CreateString(params.user->c_str()))) {
            return ESP_ERR_NO_MEM;
        }
    }

    if (!params.extra_json.empty()) {
        JsonPtr extra_obj{cJSON_ParseWithLength(params.extra_json.data(), params.extra_json.size())};
        if (!extra_obj || !cJSON_IsObject(extra_obj.get())) {
            return ESP_ERR_INVALID_ARG;
        }
        for (cJSON *child = extra_obj->child; child;) {
            cJSON *next = child->next;
            if (child->string && child->string[0] != '\0') {
                std::string key{child->string};
                cJSON *detached = cJSON_DetachItemViaPointer(extra_obj.get(), child);
                if (!json_set_item(root, key.c_str(), detached)) {
                    return ESP_ERR_NO_MEM;
                }
            }
            child = next;
        }
    }

    for (const auto &[key, val] : params.custom) {
        if (key.empty()) {
            return ESP_ERR_INVALID_ARG;
        }

        esp_err_t parse_err = ESP_OK;
        cJSON *item = std::visit(
            Overloaded{
                [](std::monostate) -> cJSON * { return cJSON_CreateNull(); },
                [](bool b) -> cJSON * { return cJSON_CreateBool(b); },
                [](int64_t n) -> cJSON * { return cJSON_CreateNumber(static_cast<double>(n)); },
                [](double d) -> cJSON * { return cJSON_CreateNumber(d); },
                [](const std::string &s) -> cJSON * { return cJSON_CreateString(s.c_str()); },
                [&parse_err](const RawJson &raw) -> cJSON * {
                    if (raw.json.empty()) {
                        parse_err = ESP_ERR_INVALID_ARG;
                        return nullptr;
                    }
                    cJSON *parsed = cJSON_ParseWithLength(raw.json.data(), raw.json.size());
                    if (!parsed) {
                        parse_err = ESP_ERR_INVALID_ARG;
                    }
                    return parsed;
                },
            },
            val.storage());

        if (parse_err != ESP_OK) {
            return parse_err;
        }
        if (!item || !json_set_item(root, key.c_str(), item)) {
            return ESP_ERR_NO_MEM;
        }
    }

    return ESP_OK;
}

} // namespace

std::string build_endpoint_url(std::string_view base_url, std::string_view endpoint_path)
{
    while (!base_url.empty() && base_url.back() == '/') {
        base_url.remove_suffix(1);
    }
    if (base_url.empty()) {
        return {};
    }

    std::string_view path = endpoint_path.empty() ? DEFAULT_ENDPOINT_PATH : endpoint_path;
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

esp_err_t build_request_json(std::string_view default_model,
                             const std::optional<Params> &default_params,
                             std::span<const Message> messages,
                             const std::optional<Params> &request_params,
                             bool stream,
                             std::string &out_json)
{
    out_json.clear();
    if (messages.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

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

    JsonPtr root{cJSON_CreateObject()};
    if (!root) {
        return ESP_ERR_NO_MEM;
    }

    if (!cJSON_AddStringToObject(root.get(), "model", std::string{model}.c_str())) {
        return ESP_ERR_NO_MEM;
    }

    cJSON *messages_arr = cJSON_AddArrayToObject(root.get(), "messages");
    if (!messages_arr) {
        return ESP_ERR_NO_MEM;
    }

    for (const auto &m : messages) {
        if (m.role.empty()) {
            return ESP_ERR_INVALID_ARG;
        }
        JsonPtr msg_obj{cJSON_CreateObject()};
        if (!msg_obj ||
            !cJSON_AddStringToObject(msg_obj.get(), "role", m.role.c_str()) ||
            !cJSON_AddStringToObject(msg_obj.get(), "content", m.content.c_str())) {
            return ESP_ERR_NO_MEM;
        }
        cJSON_AddItemToArray(messages_arr, msg_obj.release());
    }

    if (default_params) {
        if (const auto err = apply_params_to_json(root.get(), *default_params); err != ESP_OK) {
            return err;
        }
    }

    if (request_params) {
        if (const auto err = apply_params_to_json(root.get(), *request_params); err != ESP_OK) {
            return err;
        }
    }

    // Enforce stream mode matching the called API (chat_stream vs chat)
    if (!json_set_item(root.get(), "stream", cJSON_CreateBool(stream))) {
        return ESP_ERR_NO_MEM;
    }

    CStringPtr printed{cJSON_PrintUnformatted(root.get())};
    if (!printed) {
        return ESP_ERR_NO_MEM;
    }
    out_json.assign(printed.get());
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

esp_err_t parse_chat_response(std::string_view body, Response &out_response)
{
    if (body.empty()) {
        out_response.error_message = "Empty response body";
        return ESP_ERR_INVALID_RESPONSE;
    }

    JsonPtr root{cJSON_ParseWithLength(body.data(), body.size())};
    if (!root) {
        out_response.error_message = "Failed to parse JSON response";
        return ESP_ERR_INVALID_RESPONSE;
    }

    if (auto api_err = extract_error_from_json(root.get()); api_err) {
        out_response.error_message = std::move(*api_err);
        return ESP_FAIL;
    }

    if (const auto *usage_obj = cJSON_GetObjectItemCaseSensitive(root.get(), "usage");
        parse_usage_obj(usage_obj, out_response.usage)) {
        out_response.has_usage = true;
    }

    if (const auto *choices = cJSON_GetObjectItemCaseSensitive(root.get(), "choices");
        cJSON_IsArray(choices) && cJSON_GetArraySize(choices) > 0) {
        if (const auto *choice0 = cJSON_GetArrayItem(choices, 0); cJSON_IsObject(choice0)) {
            if (const auto *finish = cJSON_GetObjectItemCaseSensitive(choice0, "finish_reason");
                cJSON_IsString(finish) && finish->valuestring) {
                out_response.finish_reason = finish->valuestring;
            }

            if (const auto *msg = cJSON_GetObjectItemCaseSensitive(choice0, "message");
                cJSON_IsObject(msg)) {
                if (const auto *content = cJSON_GetObjectItemCaseSensitive(msg, "content");
                    cJSON_IsString(content) && content->valuestring) {
                    out_response.content = content->valuestring;
                }

                const auto *reasoning = cJSON_GetObjectItemCaseSensitive(msg, "reasoning_content");
                if (!cJSON_IsString(reasoning)) {
                    reasoning = cJSON_GetObjectItemCaseSensitive(msg, "reasoning");
                }
                if (cJSON_IsString(reasoning) && reasoning->valuestring) {
                    out_response.reasoning_content = reasoning->valuestring;
                }
            }
        }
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
        .finish_reason = {},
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
        .finish_reason = finish_reason_,
        .usage = usage_,
        .has_usage = has_usage_,
        .http_status = http_status_,
    });
}

void SseParser::handle_json_payload(std::string_view json_str)
{
    JsonPtr root{cJSON_ParseWithLength(json_str.data(), json_str.size())};
    if (!root) {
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
                .finish_reason = finish_reason_,
                .usage = usage_,
                .has_usage = true,
                .http_status = http_status_,
            })) {
            return;
        }
    }

    if (const auto *choices = cJSON_GetObjectItemCaseSensitive(root.get(), "choices");
        cJSON_IsArray(choices) && cJSON_GetArraySize(choices) > 0) {
        if (const auto *choice0 = cJSON_GetArrayItem(choices, 0); cJSON_IsObject(choice0)) {
            if (const auto *finish = cJSON_GetObjectItemCaseSensitive(choice0, "finish_reason");
                cJSON_IsString(finish) && finish->valuestring && finish->valuestring[0] != '\0') {
                finish_reason_ = finish->valuestring;
            }

            if (const auto *delta = cJSON_GetObjectItemCaseSensitive(choice0, "delta");
                cJSON_IsObject(delta)) {
                const auto *reasoning = cJSON_GetObjectItemCaseSensitive(delta, "reasoning_content");
                if (!cJSON_IsString(reasoning)) {
                    reasoning = cJSON_GetObjectItemCaseSensitive(delta, "reasoning");
                }
                if (cJSON_IsString(reasoning) && reasoning->valuestring && reasoning->valuestring[0] != '\0') {
                    if (!emit(StreamEvent{
                            .type = StreamEventType::Reasoning,
                            .delta = reasoning->valuestring,
                            .finish_reason = {},
                            .usage = usage_,
                            .has_usage = has_usage_,
                            .http_status = http_status_,
                        })) {
                        return;
                    }
                }

                if (const auto *content = cJSON_GetObjectItemCaseSensitive(delta, "content");
                    cJSON_IsString(content) && content->valuestring && content->valuestring[0] != '\0') {
                    if (!emit(StreamEvent{
                            .type = StreamEventType::Content,
                            .delta = content->valuestring,
                            .finish_reason = {},
                            .usage = usage_,
                            .has_usage = has_usage_,
                            .http_status = http_status_,
                        })) {
                        return;
                    }
                }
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

} // namespace LLM::Detail
