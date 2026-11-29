#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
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
#include "max98357a.hpp"
#include "secrets.hpp"
#include "stt.hpp"
#include "system_prompt.hpp"
#include "tts.hpp"

namespace {

constexpr const char *TAG = "MILO_MAIN";

constexpr int WIFI_MAX_RETRY = 5;

constexpr EventBits_t WIFI_CONNECTED_BIT = BIT0;
constexpr EventBits_t WIFI_FAIL_BIT = BIT1;

// I2S0 数字麦克风（如 INMP441 / ICS-43434）管脚定义（ESP32-S3 安全可用 IO，避开 Strapping/USB/PSRAM）
constexpr gpio_num_t I2S_BCLK_GPIO = GPIO_NUM_4; // SCK / BCLK
constexpr gpio_num_t I2S_WS_GPIO = GPIO_NUM_5;   // WS / LRCLK
constexpr gpio_num_t I2S_DIN_GPIO = GPIO_NUM_6;  // SD / DOUT

// I2S1 MAX98357A 数字功放管脚定义（与麦克风独立 I2S 控制器，支持同时收发）
constexpr gpio_num_t I2S_SPK_BCLK_GPIO = GPIO_NUM_15; // BCLK
constexpr gpio_num_t I2S_SPK_WS_GPIO = GPIO_NUM_16;   // LRC / LRCLK
constexpr gpio_num_t I2S_SPK_DOUT_GPIO = GPIO_NUM_17; // DIN (ESP32 DOUT -> MAX98357A DIN)
constexpr gpio_num_t I2S_SPK_SD_GPIO = GPIO_NUM_NC;   // 可选 SD 关断脚，未接则保持 GPIO_NUM_NC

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

[[maybe_unused]] [[nodiscard]] esp_err_t wifi_connect_sta()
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

[[maybe_unused]] void stt_test_task([[maybe_unused]] void *arg)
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

[[maybe_unused]] void speaker_test_task([[maybe_unused]] void *arg)
{
    MAX98357A::Speaker speaker;
    const MAX98357A::Config cfg{
        .i2s_port = I2S_NUM_1,
        .bclk_gpio = I2S_SPK_BCLK_GPIO,
        .ws_gpio = I2S_SPK_WS_GPIO,
        .dout_gpio = I2S_SPK_DOUT_GPIO,
        .sd_gpio = I2S_SPK_SD_GPIO,
        .sample_rate = STT_SAMPLE_RATE,
        .slot_mode = I2S_SLOT_MODE_MONO,
        .volume = 60,
    };

    if (const auto err = speaker.init(cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize MAX98357A: %s", esp_err_to_name(err));
        vTaskDelete(nullptr);
        return;
    }

    ESP_LOGI(TAG, "Playing MAX98357A startup chime...");
    (void)speaker.play_tone(880, 180);
    (void)speaker.play_silence(60);
    (void)speaker.play_tone(1175, 240);
    (void)speaker.play_silence(100);

    // 录 3 秒麦克风音频并通过 MAX98357A 回放，验证全链路音频 I/O
    std::vector<int16_t> pcm_samples;
    if (record_i2s_pcm(pcm_samples) == ESP_OK && !pcm_samples.empty()) {
        ESP_LOGI(TAG, "Playing back recorded PCM (%u samples)...",
                 static_cast<unsigned>(pcm_samples.size()));
        if (const auto err = speaker.write_pcm(pcm_samples); err != ESP_OK) {
            ESP_LOGE(TAG, "Speaker playback failed: %s", esp_err_to_name(err));
        }
        (void)speaker.play_silence(100);
    }

    ESP_LOGI(TAG, "MAX98357A test completed.");
    vTaskDelete(nullptr);
}

/**
 * @brief Decoupled producer/consumer PCM16 stream player using a FreeRTOS StreamBuffer.
 *
 * Absorbs Wi-Fi / HTTPS / SSE chunk jitter via pre-buffering so I2S DMA never underruns.
 */
class PcmStreamPlayer {
public:
    PcmStreamPlayer() = default;
    ~PcmStreamPlayer() { stop(true); }

    PcmStreamPlayer(const PcmStreamPlayer &) = delete;
    PcmStreamPlayer &operator=(const PcmStreamPlayer &) = delete;

    [[nodiscard]] esp_err_t start(MAX98357A::Speaker &speaker,
                                  size_t buffer_bytes = 32768,
                                  size_t prebuffer_bytes = 16384)
    {
        stop(true);

        speaker_ = &speaker;
        prebuffer_bytes_ = std::min(prebuffer_bytes, buffer_bytes / 2U);
        finished_.store(false, std::memory_order_release);
        aborted_.store(false, std::memory_order_release);

        stream_buf_ = xStreamBufferCreate(buffer_bytes, 1);
        if (!stream_buf_) {
            return ESP_ERR_NO_MEM;
        }
        done_sem_ = xSemaphoreCreateBinary();
        if (!done_sem_) {
            vStreamBufferDelete(stream_buf_);
            stream_buf_ = nullptr;
            return ESP_ERR_NO_MEM;
        }

        const BaseType_t ok =
            xTaskCreate(&PcmStreamPlayer::playback_task_entry, "pcm_play", 4096, this, 6, &task_);
        if (ok != pdPASS) {
            vSemaphoreDelete(done_sem_);
            done_sem_ = nullptr;
            vStreamBufferDelete(stream_buf_);
            stream_buf_ = nullptr;
            return ESP_ERR_NO_MEM;
        }
        return ESP_OK;
    }

    [[nodiscard]] bool push(std::span<const uint8_t> data)
    {
        if (!stream_buf_ || aborted_.load(std::memory_order_acquire)) {
            return false;
        }
        size_t offset = 0;
        while (offset < data.size()) {
            if (aborted_.load(std::memory_order_acquire)) {
                return false;
            }
            const size_t sent = xStreamBufferSend(stream_buf_,
                                                  data.data() + offset,
                                                  data.size() - offset,
                                                  pdMS_TO_TICKS(100));
            offset += sent;
        }
        return true;
    }

    void finish_and_wait() { stop(false); }

    void abort() { stop(true); }

private:
    static void playback_task_entry(void *arg)
    {
        static_cast<PcmStreamPlayer *>(arg)->playback_loop();
    }

    void playback_loop()
    {
        // 等待预缓冲达到阈值或生产端已结束，避免开播即欠载断续
        while (!aborted_.load(std::memory_order_acquire) &&
               !finished_.load(std::memory_order_acquire) &&
               xStreamBufferBytesAvailable(stream_buf_) < prebuffer_bytes_) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }

        std::array<uint8_t, 1024> raw_chunk{};
        std::array<int16_t, 513> pcm_chunk{};
        bool has_pending_byte = false;
        uint8_t pending_byte = 0;

        while (!aborted_.load(std::memory_order_acquire)) {
            const size_t received = xStreamBufferReceive(
                stream_buf_, raw_chunk.data(), raw_chunk.size(), pdMS_TO_TICKS(50));
            if (received == 0) {
                if (finished_.load(std::memory_order_acquire)) {
                    break;
                }
                continue;
            }

            size_t idx = 0;
            size_t out_samples = 0;
            if (has_pending_byte) {
                pcm_chunk[out_samples++] = static_cast<int16_t>(
                    static_cast<uint16_t>(pending_byte) |
                    (static_cast<uint16_t>(raw_chunk[0]) << 8U));
                has_pending_byte = false;
                idx = 1;
            }

            while (idx + 1U < received) {
                pcm_chunk[out_samples++] = static_cast<int16_t>(
                    static_cast<uint16_t>(raw_chunk[idx]) |
                    (static_cast<uint16_t>(raw_chunk[idx + 1U]) << 8U));
                idx += 2U;
            }
            if (idx < received) {
                pending_byte = raw_chunk[idx];
                has_pending_byte = true;
            }

            if (out_samples > 0) {
                if (speaker_->write_pcm(std::span{pcm_chunk.data(), out_samples}) != ESP_OK) {
                    aborted_.store(true, std::memory_order_release);
                    break;
                }
            }
        }

        if (!aborted_.load(std::memory_order_acquire)) {
            (void)speaker_->play_silence(100);
        }

        xSemaphoreGive(done_sem_);
        vTaskDelete(nullptr);
    }

    void stop(bool immediate) noexcept
    {
        if (!task_) {
            return;
        }
        if (immediate) {
            aborted_.store(true, std::memory_order_release);
        }
        finished_.store(true, std::memory_order_release);
        xSemaphoreTake(done_sem_, portMAX_DELAY);
        task_ = nullptr;

        vSemaphoreDelete(done_sem_);
        done_sem_ = nullptr;
        vStreamBufferDelete(stream_buf_);
        stream_buf_ = nullptr;
        speaker_ = nullptr;
    }

    MAX98357A::Speaker *speaker_ = nullptr;
    StreamBufferHandle_t stream_buf_ = nullptr;
    SemaphoreHandle_t done_sem_ = nullptr;
    TaskHandle_t task_ = nullptr;
    size_t prebuffer_bytes_ = 0;
    std::atomic<bool> finished_{false};
    std::atomic<bool> aborted_{false};
};

void tts_test_task([[maybe_unused]] void *arg)
{
    MAX98357A::Speaker speaker;
    const MAX98357A::Config spk_cfg{
        .i2s_port = I2S_NUM_1,
        .bclk_gpio = I2S_SPK_BCLK_GPIO,
        .ws_gpio = I2S_SPK_WS_GPIO,
        .dout_gpio = I2S_SPK_DOUT_GPIO,
        .sd_gpio = I2S_SPK_SD_GPIO,
        .sample_rate = TTS::DEFAULT_SAMPLE_RATE, // MiMo-V2.5-TTS pcm16 输出为 24kHz 单声道 16-bit
        .slot_mode = I2S_SLOT_MODE_MONO,
        .volume = 70,
    };
    if (const auto err = speaker.init(spk_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize MAX98357A for TTS: %s", esp_err_to_name(err));
        vTaskDelete(nullptr);
        return;
    }

    PcmStreamPlayer player;
    // 32KB 环形缓冲（~680ms @ 24kHz PCM16），预缓冲 16KB（~340ms）后开播
    if (const auto err = player.start(speaker, 32768, 16384); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start PCM stream player: %s", esp_err_to_name(err));
        vTaskDelete(nullptr);
        return;
    }

    TTS::Config tts_cfg;
    tts_cfg.base_url = std::string{Milo::Secrets::TTS_BASE_URL};
    tts_cfg.api_key = std::string{Milo::Secrets::TTS_API_KEY};
    tts_cfg.model = std::string{Milo::Secrets::TTS_MODEL};
    tts_cfg.api_mode = TTS::ApiMode::ChatCompletions;
    tts_cfg.voice_prompt = std::string{Milo::TTS_VOICE_DESIGN_PROMPT};
    tts_cfg.voice = std::string{Milo::Secrets::TTS_VOICE};
    tts_cfg.audio_format = std::string{TTS::AudioFormat::PCM16};
    tts_cfg.timeout_ms = 60000;

    TTS::Client tts_client{std::move(tts_cfg)};

    constexpr std::string_view TEST_TEXT =
        "哥哥，你又找我什么事呀？先说好，太笨的问题我可是会笑话你的哦。";

    ESP_LOGI(TAG, "Starting TTS streaming request to %.*s (model=%.*s)...",
             static_cast<int>(Milo::Secrets::TTS_BASE_URL.size()),
             Milo::Secrets::TTS_BASE_URL.data(),
             static_cast<int>(Milo::Secrets::TTS_MODEL.size()),
             Milo::Secrets::TTS_MODEL.data());

    size_t total_audio_bytes = 0;
    size_t audio_chunk_count = 0;

    const esp_err_t err = tts_client.synthesize_stream(
        TEST_TEXT,
        [&](const TTS::StreamEvent &event) -> bool {
            switch (event.type) {
            case TTS::StreamEventType::Audio:
                ++audio_chunk_count;
                total_audio_bytes += event.audio.size();
                if (audio_chunk_count == 1U) {
                    ESP_LOGI(TAG, "Received first TTS audio chunk (%u bytes), buffering...",
                             static_cast<unsigned>(event.audio.size()));
                }
                return player.push(event.audio);

            case TTS::StreamEventType::Transcript:
                std::printf("[TTS] %.*s\n",
                            static_cast<int>(event.transcript.size()),
                            event.transcript.data());
                std::fflush(stdout);
                break;

            case TTS::StreamEventType::Usage:
                ESP_LOGI(TAG, "TTS usage: prompt=%d, completion=%d, total=%d",
                         event.usage.prompt_tokens,
                         event.usage.completion_tokens,
                         event.usage.total_tokens);
                break;

            case TTS::StreamEventType::Done:
                ESP_LOGI(TAG, "TTS stream done (%u chunks, %u audio bytes, finish_reason=%.*s)",
                         static_cast<unsigned>(audio_chunk_count),
                         static_cast<unsigned>(total_audio_bytes),
                         static_cast<int>(event.finish_reason.size()),
                         event.finish_reason.data());
                break;

            case TTS::StreamEventType::Error:
                ESP_LOGE(TAG, "TTS stream error (http=%d): %.*s",
                         event.http_status,
                         static_cast<int>(event.error_message.size()),
                         event.error_message.data());
                break;
            }
            return true;
        });

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TTS synthesize_stream failed: %s", esp_err_to_name(err));
        player.abort();
    } else {
        // 等待播放任务把缓冲池中剩余音频全部播完
        player.finish_and_wait();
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
    // xTaskCreate(speaker_test_task, "speaker_test", 8192, nullptr, 5, nullptr);
    // xTaskCreate(llm_test_task, "llm_test", 10240, nullptr, 5, nullptr);
    // xTaskCreate(stt_test_task, "stt_test", 12288, nullptr, 5, nullptr);
    xTaskCreate(tts_test_task, "tts_test", 12288, nullptr, 5, nullptr);
}
