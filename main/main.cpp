#include <memory>
#include <string>

#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "app_config.hpp"
#include "bsp.hpp"
#include "system_prompt.hpp"
#include "voice_assistant.hpp"
#include "wifi.hpp"

namespace {

constexpr const char *TAG = "MILO_MAIN";

std::unique_ptr<VoiceAssistant::Assistant> s_assistant;

[[nodiscard]] std::unique_ptr<VoiceAssistant::Config> build_assistant_config()
{
    auto cfg_ptr = std::make_unique<VoiceAssistant::Config>();
    auto &cfg = *cfg_ptr;

    // 1. 板级麦克风配置（16kHz 单声道，供 ESP-SR AFE/MultiNet7/VADNet1 与 STT 使用）
    cfg.mic = BSP::default_mic_config(WakeWord::SAMPLE_RATE);

    // 2. 板级功放配置（24kHz 单声道，匹配 MiMo-V2.5-TTS pcm16 流式输出）
    cfg.speaker = BSP::default_speaker_config(TTS::DEFAULT_SAMPLE_RATE, 100);
    cfg.speaker.software_gain = 1.8f;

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

    // 4. 流式 STT（小米 MiMo-V2.5-ASR 走 ChatCompletions；如换 Whisper 改为 AudioTranscriptions）
    cfg.stt.base_url = std::string{Milo::AppConfig::STT_BASE_URL};
    cfg.stt.api_key = std::string{Milo::AppConfig::STT_API_KEY};
    cfg.stt.model = std::string{Milo::AppConfig::STT_MODEL};
    cfg.stt.api_mode = STT::ApiMode::ChatCompletions;
    cfg.stt.timeout_ms = 30000;
    cfg.stt_params.language = "zh";

    // 5. 对话后端切换（DirectLLM 直连大模型 / AstrBot 双向 WebSocket Agent）
    cfg.backend = Milo::AppConfig::USE_ASTRBOT_BACKEND
                      ? VoiceAssistant::BackendMode::AstrBot
                      : VoiceAssistant::BackendMode::DirectLLM;

    // 5a. DirectLLM 配置（带米诺人格提示词与多轮上下文）
    cfg.llm.base_url = std::string{Milo::AppConfig::LLM_BASE_URL};
    cfg.llm.api_key = std::string{Milo::AppConfig::LLM_API_KEY};
    cfg.llm.model = std::string{Milo::AppConfig::LLM_MODEL};
    cfg.llm.timeout_ms = 60000;
    cfg.llm_params.temperature = 0.7f;
    cfg.llm_params.max_tokens = 512;
    cfg.system_prompt = std::string{Milo::SYSTEM_PROMPT};

    // 5b. AstrBot 配置（多轮记忆、工具调用与硬件控制由 AstrBot 统一托管）
    cfg.astrbot.ws_url = std::string{Milo::AppConfig::ASTRBOT_WS_URL};
    cfg.astrbot.device_id = std::string{Milo::AppConfig::ASTRBOT_DEVICE_ID};
    cfg.astrbot.token = std::string{Milo::AppConfig::ASTRBOT_TOKEN};
    cfg.astrbot.timeout_ms = 60000;

    // 6. 流式 TTS（并发接收 LLM 分句并流式推送至 PSRAM 播放缓冲）
    cfg.tts.base_url = std::string{Milo::AppConfig::TTS_BASE_URL};
    cfg.tts.api_key = std::string{Milo::AppConfig::TTS_API_KEY};
    cfg.tts.model = std::string{Milo::AppConfig::TTS_MODEL};
    cfg.tts.api_mode = TTS::ApiMode::ChatCompletions;
    cfg.tts.voice_prompt = std::string{Milo::TTS_VOICE_DESIGN_PROMPT};
    cfg.tts.voice = std::string{Milo::AppConfig::TTS_VOICE};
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

} // namespace

extern "C" void app_main()
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    const WiFi::StaConfig wifi_cfg{
        .ssid = Milo::AppConfig::WIFI_SSID,
        .password = Milo::AppConfig::WIFI_PASS,
        .disable_power_save = true,
        .auto_reconnect = true,
    };
    if (WiFi::connect_sta(wifi_cfg) != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi not connected, aborting startup.");
        return;
    }

    const auto cfg = build_assistant_config();
    s_assistant = std::make_unique<VoiceAssistant::Assistant>();
    if (const auto err = s_assistant->start(*cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start VoiceAssistant: %s", esp_err_to_name(err));
        s_assistant.reset();
        return;
    }

    ESP_LOGI(TAG, "Milo voice assistant is live! Say '你好米诺' / '米诺米诺' / '米诺' to wake.");

    if constexpr (Milo::AppConfig::USE_ASTRBOT_BACKEND &&
                  Milo::AppConfig::ASTRBOT_BOOT_TEXT_TEST) {
        ESP_LOGI(TAG, "[BootTest] Waiting 3s for AstrBot WS auth, then running direct text test...");
        vTaskDelay(pdMS_TO_TICKS(3000));
        (void)s_assistant->submit_text("你好，用一句话跟我打个招呼");
        (void)s_assistant->submit_text("把音量调到 60");
        (void)s_assistant->submit_text("帮我查一下设备当前的状态");
    }
}
