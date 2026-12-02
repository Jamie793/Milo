#include "astrbot_internal.hpp"

#include <cstdlib>
#include <memory>

#include "cJSON.h"

namespace AstrBot::Detail {

namespace {

struct CJsonDeleter {
    void operator()(cJSON *ptr) const noexcept
    {
        if (ptr) {
            cJSON_Delete(ptr);
        }
    }
};

struct CJsonStringDeleter {
    void operator()(char *ptr) const noexcept
    {
        if (ptr) {
            cJSON_free(ptr);
        }
    }
};

using JsonPtr = std::unique_ptr<cJSON, CJsonDeleter>;
using JsonStringPtr = std::unique_ptr<char, CJsonStringDeleter>;

[[nodiscard]] std::string dump_json(const cJSON *root)
{
    if (!root) {
        return {};
    }
    const JsonStringPtr raw{cJSON_PrintUnformatted(root)};
    if (!raw) {
        return {};
    }
    return std::string{raw.get()};
}

[[nodiscard]] std::string get_string_field(const cJSON *obj, const char *key)
{
    if (!obj || !key) {
        return {};
    }
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(item) && item->valuestring) {
        return std::string{item->valuestring};
    }
    return {};
}

[[nodiscard]] bool add_string_sv(cJSON *obj, const char *key, std::string_view sv)
{
    const std::string tmp{sv};
    return cJSON_AddStringToObject(obj, key, tmp.c_str()) != nullptr;
}

} // namespace

std::string build_auth_frame(std::string_view device_id,
                             std::string_view token,
                             const std::vector<std::string> &capabilities)
{
    const JsonPtr root{cJSON_CreateObject()};
    if (!root) {
        return {};
    }
    if (!cJSON_AddStringToObject(root.get(), "type", "auth") ||
        !add_string_sv(root.get(), "device_id", device_id) ||
        !add_string_sv(root.get(), "token", token)) {
        return {};
    }

    cJSON *caps = cJSON_AddArrayToObject(root.get(), "capabilities");
    if (!caps) {
        return {};
    }
    for (const auto &cap : capabilities) {
        JsonPtr item{cJSON_CreateString(cap.c_str())};
        if (!item || !cJSON_AddItemToArray(caps, item.get())) {
            return {};
        }
        (void)item.release();
    }
    return dump_json(root.get());
}

std::string build_chat_frame(std::string_view turn_id, std::string_view text)
{
    const JsonPtr root{cJSON_CreateObject()};
    if (!root) {
        return {};
    }
    if (!cJSON_AddStringToObject(root.get(), "type", "chat") ||
        !add_string_sv(root.get(), "turn_id", turn_id) ||
        !add_string_sv(root.get(), "text", text)) {
        return {};
    }
    return dump_json(root.get());
}

std::string build_cancel_frame(std::string_view turn_id)
{
    const JsonPtr root{cJSON_CreateObject()};
    if (!root) {
        return {};
    }
    if (!cJSON_AddStringToObject(root.get(), "type", "cancel") ||
        !add_string_sv(root.get(), "turn_id", turn_id)) {
        return {};
    }
    return dump_json(root.get());
}

std::string build_tool_result_frame(std::string_view call_id, const ToolResult &result)
{
    const JsonPtr root{cJSON_CreateObject()};
    if (!root) {
        return {};
    }
    if (!cJSON_AddStringToObject(root.get(), "type", "tool_result") ||
        !add_string_sv(root.get(), "call_id", call_id) ||
        !cJSON_AddBoolToObject(root.get(), "ok", result.ok)) {
        return {};
    }

    JsonPtr parsed_result;
    if (!result.result_json.empty()) {
        parsed_result.reset(
            cJSON_ParseWithLength(result.result_json.data(), result.result_json.size()));
    }
    if (!parsed_result) {
        parsed_result.reset(cJSON_CreateObject());
    }
    if (!parsed_result || !cJSON_AddItemToObject(root.get(), "result", parsed_result.get())) {
        return {};
    }
    (void)parsed_result.release();

    if (!add_string_sv(root.get(), "error", result.error)) {
        return {};
    }
    return dump_json(root.get());
}

std::optional<ServerFrame> parse_server_frame(std::string_view raw_json)
{
    if (raw_json.empty()) {
        return std::nullopt;
    }

    const JsonPtr root{cJSON_ParseWithLength(raw_json.data(), raw_json.size())};
    if (!root || !cJSON_IsObject(root.get())) {
        return std::nullopt;
    }

    const std::string type_str = get_string_field(root.get(), "type");
    if (type_str.empty()) {
        return std::nullopt;
    }

    ServerFrame frame{};
    if (type_str == "auth_ok") {
        frame.type = ServerFrameType::AuthOk;
    } else if (type_str == "auth_error") {
        frame.type = ServerFrameType::AuthError;
        frame.message = get_string_field(root.get(), "message");
    } else if (type_str == "delta") {
        frame.type = ServerFrameType::Delta;
        frame.turn_id = get_string_field(root.get(), "turn_id");
        frame.text = get_string_field(root.get(), "text");
    } else if (type_str == "status") {
        frame.type = ServerFrameType::Status;
        frame.turn_id = get_string_field(root.get(), "turn_id");
        frame.state = get_string_field(root.get(), "state");
        frame.tool = get_string_field(root.get(), "tool");
    } else if (type_str == "done") {
        frame.type = ServerFrameType::Done;
        frame.turn_id = get_string_field(root.get(), "turn_id");
    } else if (type_str == "error") {
        frame.type = ServerFrameType::Error;
        frame.turn_id = get_string_field(root.get(), "turn_id");
        frame.message = get_string_field(root.get(), "message");
    } else if (type_str == "tool_call") {
        frame.type = ServerFrameType::ToolCall;
        frame.call_id = get_string_field(root.get(), "call_id");
        frame.tool = get_string_field(root.get(), "name");
        const cJSON *args_obj = cJSON_GetObjectItemCaseSensitive(root.get(), "args");
        if (args_obj) {
            frame.args_json = dump_json(args_obj);
        } else {
            frame.args_json = "{}";
        }
    } else if (type_str == "speak") {
        frame.type = ServerFrameType::Speak;
        frame.text = get_string_field(root.get(), "text");
    } else {
        frame.type = ServerFrameType::Unknown;
    }

    return frame;
}

} // namespace AstrBot::Detail
