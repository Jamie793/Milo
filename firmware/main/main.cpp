#include <atomic>
#include <memory>
#include <string>
#include <string_view>

#include "esp_attr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "ble_config.hpp"
#include "bsp.hpp"
#include "config_store.hpp"
#include "milo_ui.hpp"
#include "system_prompt.hpp"
#include "voice_assistant.hpp"
#include "wifi.hpp"

namespace {

constexpr const char *TAG = "MILO_MAIN";
constexpr uint32_t FORCE_BLE_PROVISION_MAGIC = 0x4D494C4FU; // "MILO"
constexpr uint32_t BOOT_HOLD_PROVISION_MS = 1000;
constexpr uint32_t RUNTIME_LONG_PRESS_PROVISION_MS = 1000;
constexpr uint32_t BUTTON_POLL_INTERVAL_MS = 30;
constexpr uint32_t BUTTON_TASK_STACK_BYTES = 3072;
constexpr uint32_t PROVISION_CHIME_FREQ_HZ = 1568; // G6 单声清脆长「叮」，区分于正常双音叮咚
constexpr uint32_t PROVISION_CHIME_DURATION_MS = 220;
constexpr uint32_t PROVISION_CHIME_TAIL_SILENCE_MS = 50;

RTC_NOINIT_ATTR uint32_t s_force_ble_provision_magic;

std::unique_ptr<VoiceAssistant::Assistant> s_assistant;
std::unique_ptr<BSP::Display> s_display;
std::unique_ptr<UI::App> s_ui;
BSP::Button s_provision_button;
std::atomic<bool> s_reloading_runtime{false};
std::atomic<bool> s_provision_btn_monitor_started{false};

void trigger_live_config_reload() noexcept;
void trigger_live_config_reset() noexcept;

void init_display()
{
    s_display = std::make_unique<BSP::Display>();
    if (const auto status = s_display->init(BSP::default_display_config()); !BSP::is_ok(status)) {
        ESP_LOGW(TAG, "Display init failed: %s", BSP::status_name(status));
        s_display.reset();
        return;
    }
    s_ui = std::make_unique<UI::App>(
        *s_display,
        UI::AppCallbacks{
            .on_config_saved = []() { trigger_live_config_reload(); },
            .on_config_reset = []() { trigger_live_config_reset(); },
        });
    s_ui->show_home("正在启动…", "启动中");
}

[[nodiscard]] uint32_t monotonic_ms() noexcept
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

[[nodiscard]] bool consume_force_ble_flag() noexcept
{
    const bool matched = (esp_reset_reason() == ESP_RST_SW) &&
                         (s_force_ble_provision_magic == FORCE_BLE_PROVISION_MAGIC);
    s_force_ble_provision_magic = 0;
    return matched;
}

void play_provisioning_chime(const ConfigStore::RuntimeConfig &runtime_cfg) noexcept
{
    const uint8_t effective_vol =
        (runtime_cfg.spk_volume > 0) ? runtime_cfg.spk_volume : BSP::SPEAKER_DEFAULT_VOLUME;
    auto spk_cfg = BSP::default_speaker_config(TTS::DEFAULT_SAMPLE_RATE, effective_vol);
    spk_cfg.software_gain = runtime_cfg.spk_gain;

    BSP::Speaker speaker;
    if (const auto status = speaker.init(spk_cfg); !BSP::is_ok(status)) {
        ESP_LOGW(TAG, "Provision chime skipped, speaker init failed: %s", BSP::status_name(status));
        return;
    }

    (void)speaker.play_tone(PROVISION_CHIME_FREQ_HZ, PROVISION_CHIME_DURATION_MS);
    (void)speaker.play_silence(PROVISION_CHIME_TAIL_SILENCE_MS);
    speaker.deinit();
}

[[nodiscard]] bool is_boot_hold_provisioning_requested() noexcept
{
    if (!s_provision_button.is_initialized() || !s_provision_button.is_pressed()) {
        return false;
    }

    ESP_LOGI(TAG, "Provision button (IO%d) held at boot, keep holding %lums to enter BLE config...",
             s_provision_button.pin(),
             static_cast<unsigned long>(BOOT_HOLD_PROVISION_MS));
    const uint32_t start_ms = monotonic_ms();
    while ((monotonic_ms() - start_ms) < BOOT_HOLD_PROVISION_MS) {
        if (!s_provision_button.is_pressed()) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(BUTTON_POLL_INTERVAL_MS));
    }
    return true;
}

void provision_button_task([[maybe_unused]] void *arg)
{
    s_provision_button.reset();
    while (true) {
        if (s_provision_button.update(monotonic_ms()) == BSP::ButtonEvent::LongPress) {
            ESP_LOGW(TAG, "Provision button (IO%d) long-pressed, rebooting into BLE config mode...",
                     s_provision_button.pin());
            s_force_ble_provision_magic = FORCE_BLE_PROVISION_MAGIC;
            vTaskDelay(pdMS_TO_TICKS(50));
            esp_restart();
        }
        vTaskDelay(pdMS_TO_TICKS(BUTTON_POLL_INTERVAL_MS));
    }
}

void start_provision_button_monitor() noexcept
{
    if (!s_provision_button.is_initialized() || s_provision_btn_monitor_started.exchange(true)) {
        return;
    }
    if (xTaskCreatePinnedToCoreWithCaps(&provision_button_task,
                                        "provision_btn",
                                        BUTTON_TASK_STACK_BYTES,
                                        nullptr,
                                        3,
                                        nullptr,
                                        0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_provision_btn_monitor_started.store(false);
        ESP_LOGW(TAG, "Failed to start provision button monitor task");
    }
}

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

    // 6. 流式 TTS（仅支持小米 MiMo-V2.5-TTS / VoiceDesign）
    cfg.tts.base_url = runtime_cfg.tts_base_url.empty()
                           ? "https://api.xiaomimimo.com/v1"
                           : runtime_cfg.tts_base_url;
    cfg.tts.api_key = runtime_cfg.tts_api_key;
    cfg.tts.model = runtime_cfg.tts_model.empty()
                        ? std::string{TTS::DEFAULT_MODEL}
                        : runtime_cfg.tts_model;
    cfg.tts.api_mode = TTS::ApiMode::ChatCompletions;
    const bool is_voice_design =
        cfg.tts.model.find("voicedesign") != std::string::npos ||
        cfg.tts.model.find("VoiceDesign") != std::string::npos;
    if (is_voice_design) {
        cfg.tts.voice_prompt = runtime_cfg.tts_voice_prompt.empty()
                                   ? std::string{Milo::TTS_VOICE_DESIGN_PROMPT}
                                   : runtime_cfg.tts_voice_prompt;
        cfg.tts.voice.clear();
        cfg.tts.optimize_text_preview = runtime_cfg.tts_optimize_text_preview;
    } else {
        cfg.tts.voice_prompt = runtime_cfg.tts_voice_prompt;
        cfg.tts.voice = runtime_cfg.tts_voice.empty() ? "mimo_default" : runtime_cfg.tts_voice;
        cfg.tts.optimize_text_preview.reset();
    }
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

void enter_ble_provisioning(uint32_t idle_timeout_sec,
                            const char *reason,
                            const ConfigStore::RuntimeConfig &runtime_cfg)
{
    ESP_LOGW(TAG, "Entering BLE GATT provisioning mode (%s)", reason);
    if (s_ui) {
        s_ui->show_config(false);
    }
    play_provisioning_chime(runtime_cfg);
    if (const esp_err_t err = BleConfig::start({.idle_timeout_sec = idle_timeout_sec});
        err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start BLE provisioning: %s", esp_err_to_name(err));
    }
}

void live_config_reload_task([[maybe_unused]] void *arg)
{
    ESP_LOGI(TAG, "Applying saved configuration live without reboot...");

    if (s_assistant) {
        s_assistant->stop();
        s_assistant.reset();
    }
    if (BleConfig::is_running()) {
        BleConfig::stop();
    }
    BleConfig::release_bt_memory();

    const auto runtime_cfg = ConfigStore::load();
    const auto factory_cfg = ConfigStore::load_factory();

    if (const auto missing = find_missing_config_reason(runtime_cfg); !missing.empty()) {
        ESP_LOGW(TAG, "Live reload aborted: %s", missing.c_str());
        if (s_ui) {
            s_ui->show_config(false, "配置不完整，请补全必填项", true);
        }
        s_reloading_runtime.store(false, std::memory_order_release);
        vTaskDelete(nullptr);
        return;
    }

    if (s_ui) {
        s_ui->show_home("正在连接网络…", "连网中");
    }
    if (!connect_with_fallback(runtime_cfg)) {
        ESP_LOGW(TAG, "Live reload Wi-Fi connection failed");
        if (s_ui) {
            s_ui->show_config(false, "Wi-Fi 连接失败，请检查名称或密码", true);
        }
        s_reloading_runtime.store(false, std::memory_order_release);
        vTaskDelete(nullptr);
        return;
    }

    if (s_ui) {
        s_ui->set_home_status("正在启动语音助手…", "启动中");
    }
    const auto cfg = build_assistant_config(runtime_cfg, factory_cfg);
    s_assistant = std::make_unique<VoiceAssistant::Assistant>();
    if (const auto err = s_assistant->start(*cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to restart VoiceAssistant: %s", esp_err_to_name(err));
        s_assistant.reset();
        if (s_ui) {
            s_ui->set_home_status("语音助手启动失败", "离线");
        }
    } else {
        ESP_LOGI(TAG, "Live configuration reload succeeded, Milo voice assistant is live!");
        if (s_ui) {
            s_ui->set_home_status("语音助手已就绪", "在线");
        }
    }

    start_provision_button_monitor();
    s_reloading_runtime.store(false, std::memory_order_release);
    vTaskDelete(nullptr);
}

void live_config_reset_task([[maybe_unused]] void *arg)
{
    ESP_LOGI(TAG, "Resetting runtime state locally without Bluetooth/reboot...");
    if (s_assistant) {
        s_assistant->stop();
        s_assistant.reset();
    }
    WiFi::disconnect();
    if (s_ui) {
        s_ui->show_config(false, "用户配置已重置，请重新配置网络与接口。", false);
    }
    s_reloading_runtime.store(false, std::memory_order_release);
    vTaskDelete(nullptr);
}

void trigger_live_config_reset() noexcept
{
    if (s_reloading_runtime.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (xTaskCreatePinnedToCore(&live_config_reset_task,
                                "milo_reset",
                                6144,
                                nullptr,
                                4,
                                nullptr,
                                0) != pdPASS) {
        s_reloading_runtime.store(false, std::memory_order_release);
        ESP_LOGE(TAG, "Failed to start live config reset task");
    }
}

void trigger_live_config_reload() noexcept
{
    if (s_reloading_runtime.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    auto create_reload_task = []() noexcept {
        return xTaskCreatePinnedToCore(
                   &live_config_reload_task, "milo_reload", 8192, nullptr, 4, nullptr, 0) == pdPASS;
    };
    if (!create_reload_task()) {
        if (BleConfig::is_running()) {
            ESP_LOGW(TAG, "Internal SRAM low, releasing BLE memory before starting reload task");
            BleConfig::stop();
            BleConfig::release_bt_memory();
            if (create_reload_task()) {
                return;
            }
        }
        s_reloading_runtime.store(false, std::memory_order_release);
        ESP_LOGE(TAG,
                 "Failed to start live config reload task (free_internal=%u)",
                 static_cast<unsigned>(
                     heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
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

    if (const auto status = s_provision_button.init(
            BSP::default_provision_button_config(RUNTIME_LONG_PRESS_PROVISION_MS));
        !BSP::is_ok(status)) {
        ESP_LOGW(TAG, "Provision button init failed: %s", BSP::status_name(status));
    }

    init_display();

    const auto runtime_cfg = ConfigStore::load();

    // 0. 运行期长按 BOOT 软重启触发或开机按住 BOOT 键，直接进入 BLE 配网模式
    if (consume_force_ble_flag()) {
        enter_ble_provisioning(0, "provision button long-press", runtime_cfg);
        return;
    }
    if (is_boot_hold_provisioning_requested()) {
        enter_ble_provisioning(0, "provision button held at boot", runtime_cfg);
        return;
    }

    // 1. 未配网直接进入 BLE 配网模式（不尝试联网，持续广播等待配置）
    if (!ConfigStore::is_provisioned()) {
        enter_ble_provisioning(0, "device not provisioned", runtime_cfg);
        return;
    }

    const auto factory_cfg = ConfigStore::load_factory();
    ESP_LOGI(TAG, "Booting Milo (device_id=%s, hw_rev=%s, backend=%s)",
             factory_cfg.device_id.c_str(),
             factory_cfg.hw_rev.c_str(),
             runtime_cfg.use_astrbot ? "AstrBot" : "DirectLLM");

    // 2. 校验运行所需的全部核心配置；任意必填项缺失均自动进入 BLE 配网模式
    if (const auto missing_reason = find_missing_config_reason(runtime_cfg);
        !missing_reason.empty()) {
        enter_ble_provisioning(0, missing_reason.c_str(), runtime_cfg);
        return;
    }

    // 3. 尝试连接 Wi-Fi（失败则尝试备份；仍无法连网则自动进入 BLE 配网模式）
    if (s_ui) {
        s_ui->set_home_status("正在连接网络…", "连网中");
    }
    if (!connect_with_fallback(runtime_cfg)) {
        enter_ble_provisioning(
            BleConfig::DEFAULT_RETRY_TIMEOUT_SEC, "Wi-Fi connection failed", runtime_cfg);
        return;
    }

    // 4. 正常语音模式：彻底释放未使用的蓝牙内存，保障语音流与内部 SRAM
    BleConfig::release_bt_memory();

    if (s_ui) {
        s_ui->set_home_status("正在启动语音助手…", "启动中");
    }
    const auto cfg = build_assistant_config(runtime_cfg, factory_cfg);
    s_assistant = std::make_unique<VoiceAssistant::Assistant>();
    if (const auto err = s_assistant->start(*cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start VoiceAssistant: %s", esp_err_to_name(err));
        s_assistant.reset();
        if (s_ui) {
            s_ui->set_home_status("语音助手启动失败", "离线");
        }
        start_provision_button_monitor();
        return;
    }

    if (s_ui) {
        s_ui->set_home_status("语音助手已就绪", "在线");
    }
    start_provision_button_monitor();
    ESP_LOGI(TAG,
             "Milo voice assistant is live! Say '你好米诺' / '米诺米诺' / '米诺' to wake "
             "(hold IO%d for %lus to enter BLE config).",
             s_provision_button.pin(),
             static_cast<unsigned long>(RUNTIME_LONG_PRESS_PROVISION_MS / 1000U));
}
