#include "features/config/config_view_model.hpp"

#include <algorithm>
#include <utility>
#include <variant>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace UI::Features::Config {

namespace {

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};
template <class... Ts>
Overloaded(Ts...) -> Overloaded<Ts...>;

} // namespace

ConfigViewModel::ConfigViewModel(const Core::Device::DeviceService &service) noexcept
    : service_(service)
{
}

void ConfigViewModel::dispatch(const ConfigIntent &intent)
{
    std::visit(
        Overloaded{
            [this](const InitConfig &cmd) { handle_init(cmd); },
            [this](const BackClicked &) { emit_effect(ConfigEffect{NavigateBackToHome{}}); },
            [this](const SelectTab &cmd) {
                reduce([tab = cmd.tab](ConfigState &s) { s.active_tab = tab; });
            },
            [this](const UpdateWifiSsid &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.wifi_ssid = cmd.value; });
            },
            [this](const UpdateWifiPass &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.wifi_pass = cmd.value; });
            },
            [this](const StartWifiScan &) { handle_start_wifi_scan(); },
            [this](const PollWifiScan &) { handle_poll_wifi_scan(); },
            [this](const SelectScannedAp &cmd) {
                reduce([idx = cmd.index](ConfigState &s) {
                    if (idx < s.scanned_aps.size()) {
                        s.form.wifi_ssid = s.scanned_aps[idx].ssid;
                        s.banner_is_error = false;
                        s.banner_message = "已选择热点: " + s.form.wifi_ssid;
                    }
                });
            },
            [this](const ToggleAstrbot &cmd) {
                reduce([enabled = cmd.enabled](ConfigState &s) { s.form.use_astrbot = enabled; });
            },
            [this](const UpdateAbWsUrl &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.ab_ws_url = cmd.value; });
            },
            [this](const UpdateAbToken &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.ab_token = cmd.value; });
            },
            [this](const UpdateLlmUrl &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.llm_base_url = cmd.value; });
            },
            [this](const UpdateLlmKey &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.llm_api_key = cmd.value; });
            },
            [this](const UpdateLlmModel &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.llm_model = cmd.value; });
            },
            [this](const UpdateSttUrl &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.stt_base_url = cmd.value; });
            },
            [this](const UpdateSttKey &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.stt_api_key = cmd.value; });
            },
            [this](const UpdateSttModel &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.stt_model = cmd.value; });
            },
            [this](const UpdateTtsUrl &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.tts_base_url = cmd.value; });
            },
            [this](const UpdateTtsKey &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.tts_api_key = cmd.value; });
            },
            [this](const SelectTtsModel &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.tts_model = cmd.model; });
            },
            [this](const UpdateTtsVoicePrompt &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.tts_voice_prompt = cmd.value; });
            },
            [this](const ToggleTtsOptimize &cmd) {
                reduce([enabled = cmd.enabled](ConfigState &s) {
                    s.form.tts_optimize_text_preview = enabled;
                });
            },
            [this](const SelectTtsPresetVoice &cmd) {
                reduce([&cmd](ConfigState &s) { s.form.tts_voice = cmd.voice; });
            },
            [this](const UpdateSpkVolume &cmd) {
                const int snapped = std::clamp(((cmd.volume + 2) / 5) * 5, 0, 100);
                reduce([snapped](ConfigState &s) { s.form.spk_volume = snapped; });
            },
            [this](const UpdateSpkGainTenths &cmd) {
                const int tenths = std::clamp(cmd.tenths, 5, 30);
                reduce([tenths](ConfigState &s) {
                    s.form.spk_gain = static_cast<float>(tenths) / 10.0f;
                });
            },
            [this](const ToggleRebootAfterSave &cmd) {
                reduce([enabled = cmd.enabled](ConfigState &s) { s.reboot_after_save = enabled; });
            },
            [this](const SaveClicked &) { handle_save(); },
            [this](const OpenResetDialog &) {
                reduce([](ConfigState &s) {
                    if (!s.resetting) {
                        s.show_reset_dialog = true;
                    }
                });
            },
            [this](const CancelResetDialog &) {
                reduce([](ConfigState &s) { s.show_reset_dialog = false; });
            },
            [this](const ConfirmReset &) { handle_confirm_reset(); },
        },
        intent);
}

void ConfigViewModel::handle_init(const InitConfig &cmd)
{
    auto info = service_.load_info();
    auto cfg = service_.load_config();
    if (cfg.tts_base_url.empty()) {
        cfg.tts_base_url = std::string{MIMO_DEFAULT_BASE_URL};
    }
    if (cfg.tts_model.empty()) {
        cfg.tts_model = std::string{MIMO_MODEL_VOICE_DESIGN};
    }
    if (cfg.tts_voice.empty()) {
        cfg.tts_voice = "mimo_default";
    }
    cfg.spk_volume = std::clamp(cfg.spk_volume, 0, 100);
    cfg.spk_gain = std::clamp(cfg.spk_gain, 0.5f, 3.0f);

    reduce([&](ConfigState &s) {
        s.info = std::move(info);
        s.form = std::move(cfg);
        s.allow_back = cmd.allow_back;
        s.active_tab = ConfigTab::Network;
        s.reboot_after_save = false;
        s.scanning_wifi = false;
        s.scanned_aps.clear();
        ++s.ap_list_version;
        s.show_reset_dialog = false;
        s.resetting = false;
        s.banner_message = cmd.initial_notice;
        s.banner_is_error = cmd.notice_is_error;
    });
}

void ConfigViewModel::handle_start_wifi_scan()
{
    if (scanning_wifi_.exchange(true)) {
        return;
    }
    scan_result_ready_.store(false, std::memory_order_release);
    reduce([](ConfigState &s) {
        s.scanning_wifi = true;
        s.banner_is_error = false;
        s.banner_message = "正在扫描周边 Wi-Fi 热点…";
    });

    if (xTaskCreatePinnedToCore(&ConfigViewModel::wifi_scan_task,
                                "ui_wifi_scan",
                                6144,
                                this,
                                3,
                                nullptr,
                                0) != pdPASS) {
        scanning_wifi_.store(false, std::memory_order_release);
        reduce([](ConfigState &s) {
            s.scanning_wifi = false;
            s.banner_is_error = true;
            s.banner_message = "扫描热点失败";
        });
    }
}

void ConfigViewModel::wifi_scan_task(void *arg)
{
    auto *self = static_cast<ConfigViewModel *>(arg);
    std::vector<Core::Device::WifiAp> aps;
    std::string err;
    const bool ok = self->service_.scan_wifi(aps, err);
    {
        std::lock_guard<std::mutex> lock(self->scan_mutex_);
        self->scan_ok_ = ok;
        self->scan_error_ = std::move(err);
        self->pending_aps_ = std::move(aps);
    }
    self->scan_result_ready_.store(true, std::memory_order_release);
    self->scanning_wifi_.store(false, std::memory_order_release);
    vTaskDelete(nullptr);
}

void ConfigViewModel::handle_poll_wifi_scan()
{
    if (!scan_result_ready_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    bool ok = false;
    std::string err;
    std::vector<Core::Device::WifiAp> aps;
    {
        std::lock_guard<std::mutex> lock(scan_mutex_);
        ok = scan_ok_;
        err = std::move(scan_error_);
        aps = std::move(pending_aps_);
    }

    reduce([&](ConfigState &s) {
        s.scanning_wifi = false;
        if (ok) {
            s.scanned_aps = std::move(aps);
            ++s.ap_list_version;
            s.banner_is_error = false;
            if (s.scanned_aps.empty()) {
                s.banner_message = "没有发现附近的热点，可以手动输入 Wi-Fi 名称。";
            } else {
                s.banner_message = "已发现 " + std::to_string(s.scanned_aps.size()) +
                                   " 个热点，请点击下方选择。";
            }
        } else {
            s.banner_is_error = true;
            s.banner_message = err.empty() ? "扫描热点失败" : err;
        }
    });
}

void ConfigViewModel::handle_save()
{
    const auto &f = state_.form;
    if (f.wifi_ssid.empty()) {
        reduce([](ConfigState &s) {
            s.banner_is_error = true;
            s.banner_message = "请先填写或扫描选择 Wi-Fi 名称哦~";
        });
        return;
    }
    if (f.use_astrbot && f.ab_ws_url.empty()) {
        reduce([](ConfigState &s) {
            s.banner_is_error = true;
            s.banner_message =
                "已开启 AstrBot 后端，请填写 WebSocket 地址 (如 ws://192.168.1.10:8765)";
        });
        return;
    }
    if (!f.use_astrbot && f.llm_base_url.empty()) {
        reduce([](ConfigState &s) {
            s.banner_is_error = true;
            s.banner_message = "直连 LLM 模式请先填写 LLM Base URL 哦~";
        });
        return;
    }

    std::string err;
    if (!service_.save_config(state_.form, err)) {
        reduce([&err](ConfigState &s) {
            s.banner_is_error = true;
            s.banner_message = err.empty() ? "保存失败" : err;
        });
        return;
    }

    if (state_.reboot_after_save) {
        reduce([](ConfigState &s) {
            s.banner_is_error = false;
            s.banner_message = "配置已保存，米诺正在重启，稍后将自动连网启动。";
        });
        service_.schedule_reboot(450);
    } else {
        reduce([](ConfigState &s) {
            s.banner_is_error = false;
            s.banner_message = "配置已保存，正在刷新生效…";
        });
        emit_effect(ConfigEffect{ApplyConfigLive{}});
    }
}

void ConfigViewModel::handle_confirm_reset()
{
    if (state_.resetting) {
        return;
    }
    reduce([](ConfigState &s) {
        s.show_reset_dialog = false;
        s.resetting = true;
    });

    std::string err;
    if (service_.reset_config(err)) {
        reduce([](ConfigState &s) {
            s.banner_is_error = false;
            s.banner_message = "用户配置已重置，正在刷新页面…";
        });
        emit_effect(ConfigEffect{ResetConfigLive{}});
    } else {
        reduce([&err](ConfigState &s) {
            s.resetting = false;
            s.banner_is_error = true;
            s.banner_message = err.empty() ? "重置失败" : err;
        });
    }
}

} // namespace UI::Features::Config
