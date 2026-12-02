#pragma once

#include <string_view>

#include "esp_err.h"

namespace WiFi {

inline constexpr int DEFAULT_MAX_RETRY = 5;

struct StaConfig {
    std::string_view ssid;
    std::string_view password;
    int max_retry = DEFAULT_MAX_RETRY;
    bool disable_power_save = true; /**< Use WIFI_PS_NONE for lowest HTTPS/audio latency */
    bool auto_reconnect = true;     /**< Keep reconnecting if AP drops after initial connect */
};

/**
 * @brief Initialize Wi-Fi STA mode and block until connected or max retries exceeded.
 *
 * Initializes esp_netif, the default event loop (if not already created), and the Wi-Fi STA
 * driver, then connects to the specified AP.
 */
[[nodiscard]] esp_err_t connect_sta(const StaConfig &config);

/**
 * @brief Check whether Wi-Fi STA currently holds an IP address.
 */
[[nodiscard]] bool is_connected() noexcept;

/**
 * @brief Disconnect and release Wi-Fi STA resources.
 */
void disconnect() noexcept;

} // namespace WiFi
