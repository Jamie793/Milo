#include <algorithm>
#include <memory>
#include <string>
#include <string_view>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

#include "secrets.hpp"
#include "system_prompt.hpp"
#include "voice_assistant.hpp"

namespace {

constexpr const char *TAG = "MILO_MAIN";

constexpr int WIFI_MAX_RETRY = 5;

constexpr EventBits_t WIFI_CONNECTED_BIT = BIT0;
constexpr EventBits_t WIFI_FAIL_BIT = BIT1;

// I2S0 INMP441 数字麦克风管脚定义（ESP32-S3 安全可用 IO，避开 Strapping/USB/PSRAM）
constexpr gpio_num_t I2S_MIC_BCLK_GPIO = GPIO_NUM_4; // SCK / BCLK
constexpr gpio_num_t I2S_MIC_WS_GPIO = GPIO_NUM_5;   // WS / LRCLK
constexpr gpio_num_t I2S_MIC_DIN_GPIO = GPIO_NUM_6;  // SD / DOUT

// I2S1 MAX98357A 数字功放管脚定义（与麦克风独立 I2S 控制器，支持同时收发）
constexpr gpio_num_t I2S_SPK_BCLK_GPIO = GPIO_NUM_15; // BCLK
constexpr gpio_num_t I2S_SPK_WS_GPIO = GPIO_NUM_16;   // LRC / LRCLK
constexpr gpio_num_t I2S_SPK_DOUT_GPIO = GPIO_NUM_17; // DIN (ESP32 DOUT -> MAX98357A DIN)
constexpr gpio_num_t I2S_SPK_SD_GPIO = GPIO_NUM_NC;   // 可选 SD 关断脚，未接则保持 GPIO_NUM_NC

EventGroupHandle_t s_wifi_event_group = nullptr;
int s_retry_num = 0;
std::unique_ptr<VoiceAssistant::Assistant> s_assistant;

void wifi_event_handler([[maybe_unused]] void *arg,
                        esp_event_base_t event_base,
                        int32_t event_id,
                        void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_retry_num < WIFI_MAX_RETRY) {
            s_retry_num++;
            ESP_LOGW(TAG, "Wi-Fi disconnected, retrying (%d/%d)...", s_retry_num, WIFI_MAX_RETRY);
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        const auto *event = static_cast<const ip_event_got_ip_t *>(event_data);
        ESP_LOGI(TAG, "Wi-Fi connected, IP: " IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_num = 0;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

[[nodiscard]] esp_err_t wifi_connect_sta()
{
    s_wifi_event_group = xEventGroupCreate();
    if (!s_wifi_event_group) {
        return ESP_ERR_NO_MEM;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, nullptr, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, nullptr, nullptr));

    wifi_config_t wifi_cfg{};
    std::copy_n(Milo::Secrets::WIFI_SSID.data(),
                std::min(Milo::Secrets::WIFI_SSID.size(), sizeof(wifi_cfg.sta.ssid) - 1),
                wifi_cfg.sta.ssid);
    std::copy_n(Milo::Secrets::WIFI_PASS.data(),
                std::min(Milo::Secrets::WIFI_PASS.size(), sizeof(wifi_cfg.sta.password) - 1),
                wifi_cfg.sta.password);
    wifi_cfg.sta.threshold.authmode =
        Milo::Secrets::WIFI_PASS.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Connecting to Wi-Fi SSID: %.*s",
             static_cast<int>(Milo::Secrets::WIFI_SSID.size()), Milo::Secrets::WIFI_SSID.data());
    const EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
                                                 WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                                 pdFALSE,
                                                 pdFALSE,
                                                 portMAX_DELAY);

    if (bits & WIFI_CONNECTED_BIT) {
        return ESP_OK;
    }
    ESP_LOGE(TAG, "Failed to connect to Wi-Fi SSID: %.*s",
             static_cast<int>(Milo::Secrets::WIFI_SSID.size()), Milo::Secrets::WIFI_SSID.data());
    return ESP_FAIL;
}

[[nodiscard]] std::unique_ptr<VoiceAssistant::Config> build_assistant_config()
{
    auto cfg_ptr = std::make_unique<VoiceAssistant::Config>();
    auto &cfg = *cfg_ptr;

    // 1. INMP441 麦克风（16kHz 单声道，供 ESP-SR AFE/MultiNet7/VADNet1 与 STT 使用）
    cfg.mic = INMP441::Config{
        .i2s_port = I2S_NUM_0,
        .bclk_gpio = I2S_MIC_BCLK_GPIO,
        .ws_gpio = I2S_MIC_WS_GPIO,
        .din_gpio = I2S_MIC_DIN_GPIO,
        .sample_rate = WakeWord::SAMPLE_RATE,
        .channel_mode = INMP441::ChannelMode::Auto,
    };

    // 2. MAX98357A 功放（24kHz 单声道，匹配 MiMo-V2.5-TTS pcm16 流式输出）
    cfg.speaker = MAX98357A::Config{
        .i2s_port = I2S_NUM_1,
        .bclk_gpio = I2S_SPK_BCLK_GPIO,
        .ws_gpio = I2S_SPK_WS_GPIO,
        .dout_gpio = I2S_SPK_DOUT_GPIO,
        .sd_gpio = I2S_SPK_SD_GPIO,
        .sample_rate = TTS::DEFAULT_SAMPLE_RATE,
        .slot_mode = I2S_SLOT_MODE_MONO,
        .volume = 100,
    };

    // 3. ESP-SR MultiNet7 自定义中文唤醒词 + VADNet1 端点检测
    cfg.wake_word.wake_phrases = {
        {1, "ni hao mi nuo"},
        {2, "mi nuo mi nuo"},
        {3, "xiao mi nuo"},
        {4, "mi nuo"},
    };
    cfg.wake_word.det_threshold = 0.50f;
    cfg.wake_word.vad_min_speech_ms = 160;
    cfg.wake_word.vad_min_noise_ms = 650;

    // 4. 流式 STT（小米 MiMo-V2.5-ASR 走 ChatCompletions；如换 Whisper 改为 AudioTranscriptions）
    cfg.stt.base_url = std::string{Milo::Secrets::STT_BASE_URL};
    cfg.stt.api_key = std::string{Milo::Secrets::STT_API_KEY};
    cfg.stt.model = std::string{Milo::Secrets::STT_MODEL};
    cfg.stt.api_mode = STT::ApiMode::ChatCompletions;
    cfg.stt.timeout_ms = 30000;
    cfg.stt_params.language = "zh";

    // 5. 流式 LLM（带米诺人格提示词与多轮上下文）
    cfg.llm.base_url = std::string{Milo::Secrets::LLM_BASE_URL};
    cfg.llm.api_key = std::string{Milo::Secrets::LLM_API_KEY};
    cfg.llm.model = std::string{Milo::Secrets::LLM_MODEL};
    cfg.llm.timeout_ms = 60000;
    cfg.llm_params.temperature = 0.7f;
    cfg.llm_params.max_tokens = 512;
    cfg.system_prompt = std::string{Milo::SYSTEM_PROMPT};

    // 6. 流式 TTS（并发接收 LLM 分句并流式推送至 PSRAM 播放缓冲）
    cfg.tts.base_url = std::string{Milo::Secrets::TTS_BASE_URL};
    cfg.tts.api_key = std::string{Milo::Secrets::TTS_API_KEY};
    cfg.tts.model = std::string{Milo::Secrets::TTS_MODEL};
    cfg.tts.api_mode = TTS::ApiMode::ChatCompletions;
    cfg.tts.voice_prompt = std::string{Milo::TTS_VOICE_DESIGN_PROMPT};
    cfg.tts.voice = std::string{Milo::Secrets::TTS_VOICE};
    cfg.tts.audio_format = std::string{TTS::AudioFormat::PCM16};
    cfg.tts.timeout_ms = 60000;

    // 7. 连续对话与流式播放缓冲参数
    cfg.listen_timeout_ms = 6000;
    cfg.follow_up_timeout_ms = 5000;
    cfg.max_speech_ms = 12000;
    cfg.min_speech_ms = 250;
    cfg.max_history_turns = 6;
    cfg.pcm_buffer_bytes = 65536;
    cfg.pcm_prebuffer_bytes = 12288;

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

    if (wifi_connect_sta() != ESP_OK) {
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
}
