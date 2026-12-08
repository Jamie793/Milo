#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace UI::Core::Device {

struct DeviceInfo {
    std::string device_id;
    std::string hw_rev;
    std::string fw;
};

struct WifiAp {
    std::string ssid;
    int rssi = -100;
    bool auth = true;
};

struct DeviceConfig {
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
    float spk_gain = 1.8f;
};

struct DeviceState {
    DeviceInfo info;
    DeviceConfig config;
    std::vector<WifiAp> scanned_wifi;
};

} // namespace UI::Core::Device
