#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "esp_err.h"

namespace ConfigStore {

inline constexpr const char *PARTITION_LABEL = "milo_cfg";
inline constexpr const char *USER_NAMESPACE = "milo";
inline constexpr const char *FACTORY_NAMESPACE = "factory";

inline constexpr uint8_t DEFAULT_SPEAKER_VOLUME = 100;
inline constexpr float DEFAULT_SPEAKER_GAIN = 1.8f;
inline constexpr std::string_view DEFAULT_HW_REV = "v1.0";

struct RuntimeConfig {
    bool provisioned = false;

    std::string wifi_ssid;
    std::string wifi_pass;

    bool use_astrbot = false;
    std::string ab_ws_url;
    std::string ab_token;

    std::string stt_base_url;
    std::string stt_api_key;
    std::string stt_model;

    std::string tts_base_url;
    std::string tts_api_key;
    std::string tts_model;
    std::string tts_voice_prompt;
    std::string tts_voice;
    bool tts_optimize_text_preview = false;

    std::string llm_base_url;
    std::string llm_api_key;
    std::string llm_model;

    uint8_t spk_volume = DEFAULT_SPEAKER_VOLUME;
    float spk_gain = DEFAULT_SPEAKER_GAIN;
};

struct FactoryConfig {
    std::string device_id;
    std::string hw_rev{DEFAULT_HW_REV};
    bool factory_lock = false;
};

struct WifiCredentials {
    std::string ssid;
    std::string password;
};

/**
 * @brief Initialize the dedicated `milo_cfg` NVS partition.
 */
[[nodiscard]] esp_err_t init();

/**
 * @brief Return the default MAC-derived device_id (e.g., "Milo_AABBCC").
 */
[[nodiscard]] std::string default_device_id();

/**
 * @brief Check whether the device has been provisioned with Wi-Fi settings.
 */
[[nodiscard]] bool is_provisioned();

/**
 * @brief Load user runtime configuration from the `milo` namespace.
 */
[[nodiscard]] RuntimeConfig load();

/**
 * @brief Apply an incremental JSON patch to the `milo` namespace.
 *
 * Empty sensitive fields (wifi_pass, ab_token, *_api_key) are ignored so existing
 * secrets are preserved. Sets `provisioned = true` when a non-empty `wifi_ssid`
 * is present after patching.
 */
[[nodiscard]] esp_err_t apply_json_patch(std::string_view json_str, std::string &err_out);

/**
 * @brief Export masked runtime configuration JSON (secrets omitted, *_set booleans added).
 */
[[nodiscard]] std::string export_masked_json(const RuntimeConfig &cfg);

/**
 * @brief Erase only the `milo` user namespace (preserves `factory` namespace).
 */
[[nodiscard]] esp_err_t reset();

/**
 * @brief Load factory identity configuration from the `factory` namespace.
 */
[[nodiscard]] FactoryConfig load_factory();

/**
 * @brief Apply an incremental JSON patch to the `factory` namespace.
 *
 * Rejected with ESP_ERR_INVALID_STATE if `factory_lock` is true and `allow_unlock` is false.
 */
[[nodiscard]] esp_err_t apply_factory_patch(std::string_view json_str,
                                            bool allow_unlock,
                                            std::string &err_out);

/**
 * @brief Export factory configuration as JSON.
 */
[[nodiscard]] std::string export_factory_json(const FactoryConfig &cfg);

/**
 * @brief Load the last verified backup Wi-Fi credentials, if any.
 */
[[nodiscard]] std::optional<WifiCredentials> load_backup_wifi();

/**
 * @brief Record a successfully connected Wi-Fi AP as the backup fallback.
 */
[[nodiscard]] esp_err_t mark_wifi_verified(std::string_view ssid, std::string_view pass);

} // namespace ConfigStore
