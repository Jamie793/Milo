#include <memory>
#include <string>
#include <string_view>

#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "ble_config.hpp"
#include "bsp.hpp"
#include "config_store.hpp"
#include "system_prompt.hpp"
#include "voice_assistant.hpp"
#include "wifi.hpp"

namespace {

constexpr const char *TAG = "MILO_MAIN";

std::unique_ptr<VoiceAssistant::Assistant> s_assistant;

[[nodiscard]] std::unique_ptr<VoiceAssistant::Config> build_assistant_config(
    const ConfigStore::RuntimeConfig &runtime_cfg,
    const ConfigStore::FactoryConfig &factory_cfg)
{
    auto cfg_ptr = std::make_unique<VoiceAssistant::Config>();
    auto &cfg = *cfg_ptr;

    // 1. 板级麦克风配置（16kHz 单声道，供 ESP-SR AFE/MultiNet7/VADNet1 与 STT 使用）
    cfg.mic = BSP::default_mic_config(WakeWord::SAMPLE_RATE);

    // 2. 板级功放配置（24kHz 单声道，匹配 MiMo-V2.5-TTS pcm16 流式输出）
    cfg.speaker = BSP::default_speaker_config(TTS::DEFAULT_SAMPLE_RATE, runtime_cfg.spk_volume);
    cfg.speaker.software_gain = runtime_cfg.spk_gain;

    // 3. ESP-SR MultiNet7 自定义中文唤醒词 + VADNet1 端点检测
    cfg.wake_word.wake_phrases = {
        {1, "ni hao mi nuo"},
        {2, "mi nuo mi nuo"},
        {3, "xiao mi nuo"},
        {4, "mi nuo"},
    };
    cfg.wake_word.det_threshold = 0.50f;
    cfg.wake_word.vad_min_speech_ms = 160;
    cfg.wake_word.vad_min_noise_ms = 450;
    cfg.wake_word.enable_ns = false;

    // 4. 流式 STT
    cfg.stt.base_url = runtime_cfg.stt_base_url;
    cfg.stt.api_key = runtime_cfg.stt_api_key;
    cfg.stt.model = runtime_cfg.stt_model;
    cfg.stt.api_mode = STT::ApiMode::ChatCompletions;
    cfg.stt.timeout_ms = 30000;
    cfg.stt_params.language = "zh";

    // 5. 对话后端切换（DirectLLM 直连大模型 / AstrBot 双向 WebSocket Agent）
    cfg.backend = runtime_cfg.use_astrbot
                      ? VoiceAssistant::BackendMode::AstrBot
                      : VoiceAssistant::BackendMode::DirectLLM;

    // 5a. DirectLLM 配置（带米诺人格提示词与多轮上下文）
    cfg.llm.base_url = runtime_cfg.llm_base_url;
    cfg.llm.api_key = runtime_cfg.llm_api_key;
    cfg.llm.model = runtime_cfg.llm_model;
    cfg.llm.timeout_ms = 60000;
    cfg.llm_params.temperature = 0.7f;
    cfg.llm_params.max_tokens = 512;
    cfg.system_prompt = std::string{Milo::SYSTEM_PROMPT};

    // 5b. AstrBot 配置（device_id 统一来自 factory 命名空间）
    cfg.astrbot.ws_url = runtime_cfg.ab_ws_url;
    cfg.astrbot.device_id = factory_cfg.device_id;
    cfg.astrbot.token = runtime_cfg.ab_token;
    cfg.astrbot.timeout_ms = 60000;

    // 6. 流式 TTS（并发接收 LLM 分句并流式推送至 PSRAM 播放缓冲）
    cfg.tts.base_url = runtime_cfg.tts_base_url;
    cfg.tts.api_key = runtime_cfg.tts_api_key;
    cfg.tts.model = runtime_cfg.tts_model;
    cfg.tts.api_mode = TTS::ApiMode::ChatCompletions;
    cfg.tts.voice_prompt = std::string{Milo::TTS_VOICE_DESIGN_PROMPT};
    cfg.tts.voice = runtime_cfg.tts_voice;
    cfg.tts.audio_format = std::string{TTS::AudioFormat::PCM16};
    cfg.tts.timeout_ms = 60000;

    // 7. 连续对话与流式播放缓冲参数
    cfg.listen_timeout_ms = 6000;
    cfg.follow_up_timeout_ms = 5000;
    cfg.max_speech_ms = 12000;
    cfg.min_speech_ms = 350;
    cfg.vad_min_dbfs = -42.0f;
    cfg.max_history_turns = 6;
    cfg.pcm_buffer_bytes = 65536;
    cfg.pcm_prebuffer_bytes = 0;

    return cfg_ptr;
}

[[nodiscard]] bool connect_with_fallback(const ConfigStore::RuntimeConfig &runtime_cfg)
{
    if (!runtime_cfg.wifi_ssid.empty()) {
        const WiFi::StaConfig primary_cfg{
            .ssid = runtime_cfg.wifi_ssid,
            .password = runtime_cfg.wifi_pass,
            .disable_power_save = true,
            .auto_reconnect = true,
        };
        if (WiFi::connect_sta(primary_cfg) == ESP_OK) {
            (void)ConfigStore::mark_wifi_verified(runtime_cfg.wifi_ssid, runtime_cfg.wifi_pass);
            return true;
        }
        ESP_LOGW(TAG, "Primary Wi-Fi '%s' connection failed, checking backup...",
                 runtime_cfg.wifi_ssid.c_str());
    }

    if (const auto backup = ConfigStore::load_backup_wifi();
        backup && !backup->ssid.empty() &&
        (backup->ssid != runtime_cfg.wifi_ssid || backup->password != runtime_cfg.wifi_pass)) {
        WiFi::disconnect();
        const WiFi::StaConfig backup_cfg{
            .ssid = backup->ssid,
            .password = backup->password,
            .disable_power_save = true,
            .auto_reconnect = true,
        };
        if (WiFi::connect_sta(backup_cfg) == ESP_OK) {
            ESP_LOGW(TAG, "Connected via backup Wi-Fi '%s'", backup->ssid.c_str());
            return true;
        }
    }

    WiFi::disconnect();
    return false;
}

[[nodiscard]] std::string find_missing_config_reason(const ConfigStore::RuntimeConfig &cfg)
{
    std::string missing;
    const auto append_field = [&missing](std::string_view name) {
        if (!missing.empty()) {
            missing.append(", ");
        }
        missing.append(name);
    };

    if (cfg.wifi_ssid.empty()) {
        append_field("wifi_ssid");
    }
    if (cfg.use_astrbot) {
        if (cfg.ab_ws_url.empty()) {
            append_field("ab_ws_url");
        }
    } else {
        if (cfg.llm_base_url.empty()) {
            append_field("llm_base_url");
        }
        if (cfg.llm_model.empty()) {
            append_field("llm_model");
        }
    }
    if (cfg.stt_base_url.empty()) {
        append_field("stt_base_url");
    }
    if (cfg.stt_model.empty()) {
        append_field("stt_model");
    }
    if (cfg.tts_base_url.empty()) {
        append_field("tts_base_url");
    }
    if (cfg.tts_model.empty()) {
        append_field("tts_model");
    }

    if (missing.empty()) {
        return {};
    }
    return "missing required config: " + missing;
}

void enter_ble_provisioning(uint32_t idle_timeout_sec, const char *reason)
{
    ESP_LOGW(TAG, "Entering BLE GATT provisioning mode (%s)", reason);
    if (const esp_err_t err = BleConfig::start({.idle_timeout_sec = idle_timeout_sec});
        err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start BLE provisioning: %s", esp_err_to_name(err));
    }
}

} // namespace

extern "C" void app_main()
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    ESP_ERROR_CHECK(ConfigStore::init());

    // 1. 未配网直接进入 BLE 配网模式（不尝试联网，持续广播等待配置）
    if (!ConfigStore::is_provisioned()) {
        enter_ble_provisioning(0, "device not provisioned");
        return;
    }

    const auto runtime_cfg = ConfigStore::load();
    const auto factory_cfg = ConfigStore::load_factory();
    ESP_LOGI(TAG, "Booting Milo (device_id=%s, hw_rev=%s, backend=%s)",
             factory_cfg.device_id.c_str(),
             factory_cfg.hw_rev.c_str(),
             runtime_cfg.use_astrbot ? "AstrBot" : "DirectLLM");

    // 2. 校验运行所需的全部核心配置；任意必填项缺失均自动进入 BLE 配网模式
    if (const auto missing_reason = find_missing_config_reason(runtime_cfg);
        !missing_reason.empty()) {
        enter_ble_provisioning(0, missing_reason.c_str());
        return;
    }

    // 3. 尝试连接 Wi-Fi（失败则尝试备份；仍无法连网则自动进入 BLE 配网模式）
    if (!connect_with_fallback(runtime_cfg)) {
        enter_ble_provisioning(BleConfig::DEFAULT_RETRY_TIMEOUT_SEC, "Wi-Fi connection failed");
        return;
    }

    // 4. 正常语音模式：彻底释放未使用的蓝牙内存，保障语音流与内部 SRAM
    BleConfig::release_bt_memory();

    const auto cfg = build_assistant_config(runtime_cfg, factory_cfg);
    s_assistant = std::make_unique<VoiceAssistant::Assistant>();
    if (const auto err = s_assistant->start(*cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start VoiceAssistant: %s", esp_err_to_name(err));
        s_assistant.reset();
        return;
    }

    ESP_LOGI(TAG, "Milo voice assistant is live! Say '你好米诺' / '米诺米诺' / '米诺' to wake.");
}
