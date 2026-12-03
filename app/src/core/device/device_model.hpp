#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Milo::Core::Device {

struct DeviceInfo {
    std::string device_id;
    std::string hw_rev;
    std::string fw;
    std::string mac;
    int mtu = 23;
};

struct WifiAp {
    std::string ssid;
    int rssi = -100;
    bool auth = true;

    bool operator==(const WifiAp &) const = default;
};

struct SavedDevice {
    std::string id;        // BLE MAC / remote_id
    std::string name;      // BLE 广播名（如 Milo-2233）
    std::string device_id; // 设备身份 ID（如 Milo_112233）

    bool operator==(const SavedDevice &) const = default;
};

struct MiloRuntimeConfig {
    bool provisioned = false;

    std::string wifi_ssid;
    std::string wifi_pass;
    bool wifi_pass_set = false;

    bool use_astrbot = false;
    std::string ab_ws_url;
    std::string ab_token;
    bool ab_token_set = false;

    std::string stt_base_url;
    std::string stt_api_key;
    bool stt_api_key_set = false;
    std::string stt_model;

    std::string tts_base_url;
    std::string tts_api_key;
    bool tts_api_key_set = false;
    std::string tts_model;
    std::string tts_voice_prompt;
    std::string tts_voice;
    bool tts_optimize_text_preview = false;

    std::string llm_base_url;
    std::string llm_api_key;
    bool llm_api_key_set = false;
    std::string llm_model;

    int spk_volume = 100;
    double spk_gain = 1.8;
};

struct DeviceState {
    bool is_connected = false;
    std::string remote_id;
    std::string adv_name;
    DeviceInfo info;
    MiloRuntimeConfig config;
    std::vector<WifiAp> scanned_wifi;
};

[[nodiscard]] std::string json_escape(std::string_view input);
[[nodiscard]] DeviceInfo parse_device_info_json(std::string_view json);
[[nodiscard]] MiloRuntimeConfig parse_masked_config_json(std::string_view json);
[[nodiscard]] std::vector<WifiAp> parse_wifi_aps_json(std::string_view json);

/**
 * @brief Build minimal JSON object string containing only changed fields (empty secrets omitted).
 *        Returns "{}" if nothing changed.
 */
[[nodiscard]] std::string build_diff_patch_json(const MiloRuntimeConfig &draft,
                                                const MiloRuntimeConfig &baseline);

#ifdef MILO_FACTORY_MODE
struct FactoryConfig {
    std::string device_id;
    std::string hw_rev = "v1.0";
    bool factory_lock = false;
};

[[nodiscard]] FactoryConfig parse_factory_json(std::string_view json);
#endif

} // namespace Milo::Core::Device
