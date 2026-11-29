#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

#include "llm.hpp"
#include "secrets.hpp"
#include "stt.hpp"
#include "system_prompt.hpp"

namespace {

constexpr const char *TAG = "MILO_MAIN";

constexpr int WIFI_MAX_RETRY = 5;

constexpr EventBits_t WIFI_CONNECTED_BIT = BIT0;
constexpr EventBits_t WIFI_FAIL_BIT = BIT1;

// I2S 数字麦克风（如 INMP441 / ICS-43434）管脚定义（ESP32-S3 安全可用 IO，避开 Strapping/USB/PSRAM）
constexpr gpio_num_t I2S_BCLK_GPIO = GPIO_NUM_4; // SCK / BCLK
constexpr gpio_num_t I2S_WS_GPIO = GPIO_NUM_5;   // WS / LRCLK
constexpr gpio_num_t I2S_DIN_GPIO = GPIO_NUM_6;  // SD / DOUT

constexpr uint32_t STT_SAMPLE_RATE = 16000;
constexpr uint32_t STT_RECORD_SECONDS = 3;
constexpr size_t STT_WARMUP_SAMPLES = STT_SAMPLE_RATE / 10; // 丢弃前 100ms 麦克风上电瞬态
constexpr size_t I2S_READ_CHUNK_SAMPLES = 512;

EventGroupHandle_t s_wifi_event_group = nullptr;
int s_retry_num = 0;

class I2sRxChannel {
public:
    I2sRxChannel() = default;
    ~I2sRxChannel() { reset(); }

    I2sRxChannel(const I2sRxChannel &) = delete;
    I2sRxChannel &operator=(const I2sRxChannel &) = delete;

    [[nodiscard]] esp_err_t init(uint32_t sample_rate)
    {
        reset();

        i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
        chan_cfg.auto_clear = true;
        if (const auto err = i2s_new_channel(&chan_cfg, nullptr, &handle_); err != ESP_OK) {
            return err;
        }

        i2s_std_config_t std_cfg{};
        std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
        std_cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,
                                                               I2S_SLOT_MODE_STEREO);
        std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH; // 同时读取左右声道，自动兼容 L/R 接 GND 或 3.3V
        std_cfg.gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = I2S_BCLK_GPIO,
            .ws = I2S_WS_GPIO,
            .dout = I2S_GPIO_UNUSED,
            .din = I2S_DIN_GPIO,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        };

        if (const auto err = i2s_channel_init_std_mode(handle_, &std_cfg); err != ESP_OK) {
            reset();
            return err;
        }
        if (const auto err = i2s_channel_enable(handle_); err != ESP_OK) {
            reset();
            return err;
        }
        enabled_ = true;
        return ESP_OK;
    }

    [[nodiscard]] i2s_chan_handle_t handle() const noexcept { return handle_; }

    void reset() noexcept
    {
        if (handle_) {
            if (enabled_) {
                i2s_channel_disable(handle_);
                enabled_ = false;
            }
            i2s_del_channel(handle_);
            handle_ = nullptr;
        }
    }

private:
    i2s_chan_handle_t handle_ = nullptr;
    bool enabled_ = false;
};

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

[[nodiscard]] esp_err_t record_i2s_pcm(std::vector<int16_t> &out_pcm)
{
    ESP_LOGI(TAG, "Preparing to record in 1 second...");
    vTaskDelay(pdMS_TO_TICKS(1000));

    I2sRxChannel mic;
    if (const auto err = mic.init(STT_SAMPLE_RATE); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize I2S microphone: %s", esp_err_to_name(err));
        return err;
    }

    const size_t total_samples = static_cast<size_t>(STT_SAMPLE_RATE) * STT_RECORD_SECONDS;
    out_pcm.clear();
    out_pcm.reserve(total_samples);

    std::array<int32_t, I2S_READ_CHUNK_SAMPLES * 2> raw_buf{};
    size_t discarded = 0;
    int32_t raw_min = std::numeric_limits<int32_t>::max();
    int32_t raw_max = std::numeric_limits<int32_t>::min();
    int32_t pcm_peak = 0;
    uint64_t pcm_abs_sum = 0;
    size_t left_non_zero = 0;
    size_t right_non_zero = 0;

    ESP_LOGI(TAG, "Recording %lu seconds via I2S (BCLK=IO%d, WS=IO%d, DIN=IO%d)...",
             static_cast<unsigned long>(STT_RECORD_SECONDS),
             static_cast<int>(I2S_BCLK_GPIO),
             static_cast<int>(I2S_WS_GPIO),
             static_cast<int>(I2S_DIN_GPIO));

    while (out_pcm.size() < total_samples) {
        size_t bytes_read = 0;
        if (const auto err = i2s_channel_read(
                mic.handle(),
                raw_buf.data(),
                raw_buf.size() * sizeof(int32_t),
                &bytes_read,
                pdMS_TO_TICKS(1000));
            err != ESP_OK) {
            ESP_LOGE(TAG, "i2s_channel_read failed: %s", esp_err_to_name(err));
            return err;
        }

        const size_t frames = bytes_read / (sizeof(int32_t) * 2);
        for (size_t i = 0; i < frames && out_pcm.size() < total_samples; ++i) {
            if (discarded < STT_WARMUP_SAMPLES) {
                ++discarded;
                continue;
            }
            const int32_t left = raw_buf[i * 2];
            const int32_t right = raw_buf[i * 2 + 1];
            if (left != 0) {
                ++left_non_zero;
            }
            if (right != 0) {
                ++right_non_zero;
            }
            const int32_t raw = (left != 0) ? left : right;
            raw_min = std::min(raw_min, raw);
            raw_max = std::max(raw_max, raw);
            // INMP441 为 32 位槽内 24 位左对齐数据，右移 14 位并限幅到 int16_t
            const int32_t scaled = std::clamp<int32_t>(
                raw >> 14,
                std::numeric_limits<int16_t>::min(),
                std::numeric_limits<int16_t>::max());
            const int32_t abs_val = (scaled < 0) ? -scaled : scaled;
            pcm_peak = std::max(pcm_peak, abs_val);
            pcm_abs_sum += static_cast<uint64_t>(abs_val);
            out_pcm.push_back(static_cast<int16_t>(scaled));
        }
    }

    const uint32_t pcm_avg_abs =
        out_pcm.empty() ? 0U : static_cast<uint32_t>(pcm_abs_sum / out_pcm.size());
    ESP_LOGI(TAG,
             "Recording finished (%u samples, left_nz=%u, right_nz=%u, raw=[%ld..%ld], pcm_peak=%ld, pcm_avg_abs=%lu)",
             static_cast<unsigned>(out_pcm.size()),
             static_cast<unsigned>(left_non_zero),
             static_cast<unsigned>(right_non_zero),
             static_cast<long>(raw_min),
             static_cast<long>(raw_max),
             static_cast<long>(pcm_peak),
             static_cast<unsigned long>(pcm_avg_abs));
    return ESP_OK;
}

[[maybe_unused]] void llm_test_task([[maybe_unused]] void *arg)
{
    LLM::Config cfg;
    cfg.base_url = std::string{Milo::Secrets::LLM_BASE_URL};
    cfg.api_key = std::string{Milo::Secrets::LLM_API_KEY};
    cfg.model = std::string{Milo::Secrets::LLM_MODEL};
    cfg.timeout_ms = 60000;

    LLM::Client client{std::move(cfg)};

    LLM::Params params;
    params.temperature = 0.7f;
    params.max_tokens = 512;
    params.custom["stream_options"] = LLM::RawJson{R"({"include_usage":true})"};

    const std::array messages = {
        LLM::Message::system(Milo::SYSTEM_PROMPT),
        LLM::Message::user("请用三句话介绍一下你自己。"),
    };

    ESP_LOGI(TAG, "Starting LLM streaming request to %.*s (model=%.*s)...",
             static_cast<int>(Milo::Secrets::LLM_BASE_URL.size()),
             Milo::Secrets::LLM_BASE_URL.data(),
             static_cast<int>(Milo::Secrets::LLM_MODEL.size()),
             Milo::Secrets::LLM_MODEL.data());

    bool in_reasoning = false;
    bool in_content = false;

    const esp_err_t err = client.chat_stream(
        messages,
        [&](const LLM::StreamEvent &event) -> bool {
            switch (event.type) {
            case LLM::StreamEventType::Reasoning:
                if (!in_reasoning) {
                    std::printf("\n[Reasoning] ");
                    in_reasoning = true;
                }
                std::fwrite(event.delta.data(), 1, event.delta.size(), stdout);
                std::fflush(stdout);
                break;

            case LLM::StreamEventType::Content:
                if (!in_content) {
                    std::printf("\n[Assistant] ");
                    in_content = true;
                }
                std::fwrite(event.delta.data(), 1, event.delta.size(), stdout);
                std::fflush(stdout);
                break;

            case LLM::StreamEventType::Usage:
                ESP_LOGI(TAG, "Usage: prompt=%d, completion=%d, total=%d",
                         event.usage.prompt_tokens,
                         event.usage.completion_tokens,
                         event.usage.total_tokens);
                break;

            case LLM::StreamEventType::Done:
                std::printf("\n");
                std::fflush(stdout);
                ESP_LOGI(TAG, "Stream done (finish_reason=%.*s)",
                         static_cast<int>(event.finish_reason.size()),
                         event.finish_reason.data());
                break;

            case LLM::StreamEventType::Error:
                std::printf("\n");
                std::fflush(stdout);
                ESP_LOGE(TAG, "Stream error (http=%d): %.*s",
                         event.http_status,
                         static_cast<int>(event.delta.size()),
                         event.delta.data());
                break;
            }
            return true;
        },
        params);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "chat_stream failed: %s", esp_err_to_name(err));
    }

    vTaskDelete(nullptr);
}

void stt_test_task([[maybe_unused]] void *arg)
{
    std::vector<int16_t> pcm_samples;
    if (const auto err = record_i2s_pcm(pcm_samples); err != ESP_OK) {
        vTaskDelete(nullptr);
        return;
    }

    STT::Config cfg;
    cfg.base_url = std::string{Milo::Secrets::STT_BASE_URL};
    cfg.api_key = std::string{Milo::Secrets::STT_API_KEY};
    cfg.model = std::string{Milo::Secrets::STT_MODEL};
    // 小米 MiMo-V2.5-ASR 走 /v1/chat/completions (input_audio base64)；
    // 若切换为 OpenAI Whisper / Groq / SiliconFlow 等 /audio/transcriptions 接口，改为 AudioTranscriptions 即可
    cfg.api_mode = STT::ApiMode::ChatCompletions;
    cfg.timeout_ms = 60000;

    STT::Client stt_client{std::move(cfg)};

    STT::Params params;
    params.language = "zh";

    ESP_LOGI(TAG, "Sending audio to STT %.*s (model=%.*s)...",
             static_cast<int>(Milo::Secrets::STT_BASE_URL.size()),
             Milo::Secrets::STT_BASE_URL.data(),
             static_cast<int>(Milo::Secrets::STT_MODEL.size()),
             Milo::Secrets::STT_MODEL.data());

    STT::Response resp;
    const esp_err_t err = stt_client.transcribe_pcm(
        pcm_samples,
        STT::PcmFormat{
            .sample_rate = STT_SAMPLE_RATE,
            .channels = 1,
            .bits_per_sample = 16,
        },
        resp,
        params);

    pcm_samples.clear();
    pcm_samples.shrink_to_fit();

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "STT failed (%s, http=%d): %s",
                 esp_err_to_name(err), resp.http_status, resp.error_message.c_str());
        vTaskDelete(nullptr);
        return;
    }

    std::printf("\n[STT] %s\n", resp.text.c_str());
    std::fflush(stdout);

    if (resp.duration) {
        ESP_LOGI(TAG, "STT duration: %.2fs", *resp.duration);
    }

    vTaskDelete(nullptr);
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
        ESP_LOGE(TAG, "Wi-Fi not connected, aborting test.");
        return;
    }

    // HTTPS + cJSON 需要较大栈空间，使用独立任务运行测试
    // xTaskCreate(llm_test_task, "llm_test", 10240, nullptr, 5, nullptr);
    xTaskCreate(stt_test_task, "stt_test", 12288, nullptr, 5, nullptr);
}
