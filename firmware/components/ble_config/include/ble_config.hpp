#pragma once

#include <cstdint>

#include "esp_err.h"

namespace BleConfig {

inline constexpr uint32_t DEFAULT_RETRY_TIMEOUT_SEC = 300;

struct Options {
    /**
     * @brief Inactivity timeout in seconds before auto-rebooting to retry normal startup.
     *        0 disables timeout (used when device is not yet provisioned).
     */
    uint32_t idle_timeout_sec = 0;
};

/**
 * @brief Start NimBLE GATT provisioning & configuration service.
 *
 * Advertises as "Milo-XXXX" with custom GATT service and handles get_config,
 * set_config, scan_wifi, reset_config, reboot, get_factory, and set_factory.
 */
[[nodiscard]] esp_err_t start(const Options &options = {});

/**
 * @brief Stop NimBLE GATT provisioning service if running.
 */
void stop() noexcept;

/**
 * @brief Return true if BLE provisioning service is currently running.
 */
[[nodiscard]] bool is_running() noexcept;

/**
 * @brief Release BLE controller memory in normal voice assistant mode.
 */
void release_bt_memory() noexcept;

} // namespace BleConfig
