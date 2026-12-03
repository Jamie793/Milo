#pragma once

#include <string>

namespace Milo::Core::Ble {

enum class ConnectionStatus {
    Disconnected = 0,
    Connecting,
    Connected,
};

struct ScanDevice {
    std::string id;
    std::string name;
    int rssi = -100;

    bool operator==(const ScanDevice &) const = default;
};

} // namespace Milo::Core::Ble
