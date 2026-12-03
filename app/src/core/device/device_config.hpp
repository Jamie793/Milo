#pragma once

#include <string_view>

namespace Milo::Core::Device {

enum class DeviceCommand {
    GetConfig,
    SetConfig,
    ScanWifi,
    ResetConfig,
    Reboot,
};

[[nodiscard]] constexpr std::string_view command_wire_name(DeviceCommand cmd) noexcept
{
    switch (cmd) {
    case DeviceCommand::GetConfig:
        return "get_config";
    case DeviceCommand::SetConfig:
        return "set_config";
    case DeviceCommand::ScanWifi:
        return "scan_wifi";
    case DeviceCommand::ResetConfig:
        return "reset_config";
    case DeviceCommand::Reboot:
        return "reboot";
    }
    return "";
}

} // namespace Milo::Core::Device
