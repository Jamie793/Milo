#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace Milo::Core::Ble {

inline constexpr std::string_view SERVICE_UUID = "4d494c4f-0001-4000-8000-00805f9b34fb";
inline constexpr std::string_view CHAR_CMD_WRITE_UUID = "4d494c4f-0002-4000-8000-00805f9b34fb";
inline constexpr std::string_view CHAR_RESP_NOTIFY_UUID = "4d494c4f-0003-4000-8000-00805f9b34fb";
inline constexpr std::string_view CHAR_DEV_INFO_UUID = "4d494c4f-0004-4000-8000-00805f9b34fb";

inline constexpr std::string_view DEVICE_NAME_PREFIX = "Milo-";

inline constexpr uint8_t FRAME_MAGIC = 0xA5;
inline constexpr size_t FRAME_HEADER_BYTES = 4;
inline constexpr size_t MAX_REASSEMBLED_BYTES = 4096;
inline constexpr uint8_t MAX_CHUNKS = 64;
inline constexpr uint16_t PREFERRED_MTU = 512;
inline constexpr uint16_t MIN_ATT_MTU = 23;

inline constexpr int DEFAULT_RPC_TIMEOUT_MS = 6000;
inline constexpr int WIFI_SCAN_RPC_TIMEOUT_MS = 14000;

} // namespace Milo::Core::Ble
