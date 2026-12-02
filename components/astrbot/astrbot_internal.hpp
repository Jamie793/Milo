#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "astrbot.hpp"

namespace AstrBot::Detail {

enum class ServerFrameType {
    Unknown = 0,
    AuthOk,
    AuthError,
    Delta,
    Status,
    Done,
    Error,
    ToolCall,
    Speak,
};

struct ServerFrame {
    ServerFrameType type = ServerFrameType::Unknown;
    std::string turn_id;
    std::string text;
    std::string state;
    std::string tool;
    std::string call_id;
    std::string args_json;
    std::string message;
};

[[nodiscard]] std::string build_auth_frame(std::string_view device_id,
                                           std::string_view token,
                                           const std::vector<std::string> &capabilities);

[[nodiscard]] std::string build_chat_frame(std::string_view turn_id,
                                           std::string_view text);

[[nodiscard]] std::string build_cancel_frame(std::string_view turn_id);

[[nodiscard]] std::string build_tool_result_frame(std::string_view call_id,
                                                  const ToolResult &result);

[[nodiscard]] std::optional<ServerFrame> parse_server_frame(std::string_view raw_json);

} // namespace AstrBot::Detail
