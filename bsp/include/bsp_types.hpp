#pragma once

namespace BSP {

using PinId = int;
inline constexpr PinId PIN_NONE = -1;

enum class Status : int {
    Ok = 0,
    InvalidArg,
    InvalidState,
    NoMem,
    Timeout,
    IoError,
    Failed,
};

[[nodiscard]] constexpr bool is_ok(Status status) noexcept
{
    return status == Status::Ok;
}

[[nodiscard]] constexpr const char *status_name(Status status) noexcept
{
    switch (status) {
    case Status::Ok:
        return "OK";
    case Status::InvalidArg:
        return "INVALID_ARG";
    case Status::InvalidState:
        return "INVALID_STATE";
    case Status::NoMem:
        return "NO_MEM";
    case Status::Timeout:
        return "TIMEOUT";
    case Status::IoError:
        return "IO_ERROR";
    case Status::Failed:
    default:
        return "FAILED";
    }
}

} // namespace BSP
