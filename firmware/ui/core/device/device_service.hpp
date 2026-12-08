#pragma once

#include <string>
#include <vector>

#include "core/device/device_model.hpp"

namespace UI::Core::Device {

/**
 * @brief Local device configuration service backed by ConfigStore NVS & ESP Wi-Fi scan.
 *
 * Mirrors app/src/core/device/device_service.hpp so the on-screen ConfigPage shares
 * the same data model and operations as the mobile app (excluding factory settings).
 */
class DeviceService {
public:
    [[nodiscard]] DeviceInfo load_info() const;
    [[nodiscard]] DeviceConfig load_config() const;

    [[nodiscard]] bool save_config(const DeviceConfig &draft, std::string &err_out) const;
    [[nodiscard]] bool reset_config(std::string &err_out) const;
    [[nodiscard]] bool scan_wifi(std::vector<WifiAp> &aps_out, std::string &err_out) const;

    void schedule_reboot(uint32_t delay_ms = 350) const;
};

} // namespace UI::Core::Device
