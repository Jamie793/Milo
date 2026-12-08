#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "core/device/device_model.hpp"

namespace UI::Features::Config {

inline constexpr std::string_view MIMO_DEFAULT_BASE_URL = "https://api.xiaomimimo.com/v1";
inline constexpr std::string_view MIMO_MODEL_VOICE_DESIGN = "mimo-v2.5-tts-voicedesign";
inline constexpr std::string_view MIMO_MODEL_PRESET = "mimo-v2.5-tts";

struct MimoPresetVoice {
    const char *id;
    const char *label;
};

inline constexpr std::array<MimoPresetVoice, 9> MIMO_PRESET_VOICES{{
    {"mimo_default", "默认"},
    {"冰糖", "冰糖 · 女"},
    {"茉莉", "茉莉 · 女"},
    {"苏打", "苏打 · 男"},
    {"白桦", "白桦 · 男"},
    {"Mia", "Mia · EN"},
    {"Chloe", "Chloe · EN"},
    {"Milo", "Milo · EN"},
    {"Dean", "Dean · EN"},
}};

[[nodiscard]] inline bool is_mimo_voice_design(std::string_view model) noexcept
{
    return model.empty() || model.find("voicedesign") != std::string_view::npos ||
           model.find("VoiceDesign") != std::string_view::npos;
}

enum class ConfigTab : size_t {
    Network = 0,
    Voice = 1,
    Audio = 2,
};

struct ConfigState {
    Core::Device::DeviceInfo info{};
    Core::Device::DeviceConfig form{};

    bool allow_back = false;
    ConfigTab active_tab = ConfigTab::Network;
    bool reboot_after_save = false;

    bool scanning_wifi = false;
    std::vector<Core::Device::WifiAp> scanned_aps{};
    uint32_t ap_list_version = 0;

    bool show_reset_dialog = false;
    bool resetting = false;

    std::string banner_message{};
    bool banner_is_error = false;
};

// User & lifecycle intents (View -> ViewModel)
struct InitConfig {
    bool allow_back = false;
    std::string initial_notice{};
    bool notice_is_error = false;
};

struct BackClicked {};
struct SelectTab {
    ConfigTab tab = ConfigTab::Network;
};

struct UpdateWifiSsid {
    std::string value;
};
struct UpdateWifiPass {
    std::string value;
};
struct StartWifiScan {};
struct PollWifiScan {};
struct SelectScannedAp {
    size_t index = 0;
};

struct ToggleAstrbot {
    bool enabled = false;
};
struct UpdateAbWsUrl {
    std::string value;
};
struct UpdateAbToken {
    std::string value;
};
struct UpdateLlmUrl {
    std::string value;
};
struct UpdateLlmKey {
    std::string value;
};
struct UpdateLlmModel {
    std::string value;
};

struct UpdateSttUrl {
    std::string value;
};
struct UpdateSttKey {
    std::string value;
};
struct UpdateSttModel {
    std::string value;
};

struct UpdateTtsUrl {
    std::string value;
};
struct UpdateTtsKey {
    std::string value;
};
struct SelectTtsModel {
    std::string model;
};
struct UpdateTtsVoicePrompt {
    std::string value;
};
struct ToggleTtsOptimize {
    bool enabled = false;
};
struct SelectTtsPresetVoice {
    std::string voice;
};

struct UpdateSpkVolume {
    int volume = 100;
};
struct UpdateSpkGainTenths {
    int tenths = 18;
};

struct ToggleRebootAfterSave {
    bool enabled = false;
};
struct SaveClicked {};

struct OpenResetDialog {};
struct CancelResetDialog {};
struct ConfirmReset {};

using ConfigIntent = std::variant<InitConfig,
                                  BackClicked,
                                  SelectTab,
                                  UpdateWifiSsid,
                                  UpdateWifiPass,
                                  StartWifiScan,
                                  PollWifiScan,
                                  SelectScannedAp,
                                  ToggleAstrbot,
                                  UpdateAbWsUrl,
                                  UpdateAbToken,
                                  UpdateLlmUrl,
                                  UpdateLlmKey,
                                  UpdateLlmModel,
                                  UpdateSttUrl,
                                  UpdateSttKey,
                                  UpdateSttModel,
                                  UpdateTtsUrl,
                                  UpdateTtsKey,
                                  SelectTtsModel,
                                  UpdateTtsVoicePrompt,
                                  ToggleTtsOptimize,
                                  SelectTtsPresetVoice,
                                  UpdateSpkVolume,
                                  UpdateSpkGainTenths,
                                  ToggleRebootAfterSave,
                                  SaveClicked,
                                  OpenResetDialog,
                                  CancelResetDialog,
                                  ConfirmReset>;

// One-shot navigation / runtime side-effects (ViewModel -> Coordinator)
struct NavigateBackToHome {};
struct ApplyConfigLive {};
struct ResetConfigLive {};

using ConfigEffect = std::variant<NavigateBackToHome, ApplyConfigLive, ResetConfigLive>;

} // namespace UI::Features::Config
