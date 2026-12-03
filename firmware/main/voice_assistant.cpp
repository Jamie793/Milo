#include "voice_assistant.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <deque>
#include <map>
#include <utility>
#include <vector>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "pcm_stream_player.hpp"
#include "sentence_splitter.hpp"

namespace VoiceAssistant {

namespace {

constexpr const char *TAG = "voice_assistant";
constexpr size_t MAX_SPEAK_QUEUE_SIZE = 4;

struct CJsonDeleter {
    void operator()(cJSON *ptr) const noexcept
    {
        if (ptr) {
            cJSON_Delete(ptr);
        }
    }
};

using JsonPtr = std::unique_ptr<cJSON, CJsonDeleter>;

[[nodiscard]] std::string trim_copy(std::string_view sv)
{
    size_t start = 0;
    while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) {
        ++start;
    }
    size_t end = sv.size();
    while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
        --end;
    }
    return std::string{sv.substr(start, end - start)};
}

[[nodiscard]] int64_t now_ms() noexcept
{
    return esp_timer_get_time() / 1000;
}

class SentenceQueue {
public:
    SentenceQueue() = default;
    ~SentenceQueue() { deinit(); }

    SentenceQueue(const SentenceQueue &) = delete;
    SentenceQueue &operator=(const SentenceQueue &) = delete;

    [[nodiscard]] esp_err_t init()
    {
        deinit();
        mutex_ = xSemaphoreCreateMutex();
        notify_ = xSemaphoreCreateBinary();
        if (!mutex_ || !notify_) {
            deinit();
            return ESP_ERR_NO_MEM;
        }
        closed_ = false;
        return ESP_OK;
    }

    void deinit() noexcept
    {
        if (mutex_) {
            vSemaphoreDelete(mutex_);
            mutex_ = nullptr;
        }
        if (notify_) {
            vSemaphoreDelete(notify_);
            notify_ = nullptr;
        }
        queue_.clear();
        closed_ = true;
    }

    void reset() noexcept
    {
        if (!mutex_) {
            return;
        }
        xSemaphoreTake(mutex_, portMAX_DELAY);
        queue_.clear();
        closed_ = false;
        xSemaphoreGive(mutex_);
        (void)xSemaphoreTake(notify_, 0);
    }

    void push(std::string sentence)
    {
        if (!mutex_ || !notify_) {
            return;
        }
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (!closed_) {
            queue_.push_back(std::move(sentence));
        }
        xSemaphoreGive(mutex_);
        xSemaphoreGive(notify_);
    }

    void close() noexcept
    {
        if (!mutex_ || !notify_) {
            return;
        }
        xSemaphoreTake(mutex_, portMAX_DELAY);
        closed_ = true;
        xSemaphoreGive(mutex_);
        xSemaphoreGive(notify_);
    }

    [[nodiscard]] bool pop(std::string &out)
    {
        if (!mutex_ || !notify_) {
            return false;
        }
        while (true) {
            xSemaphoreTake(mutex_, portMAX_DELAY);
            if (!queue_.empty()) {
                out = std::move(queue_.front());
                queue_.pop_front();
                xSemaphoreGive(mutex_);
                return true;
            }
            const bool is_closed = closed_;
            xSemaphoreGive(mutex_);
            if (is_closed) {
                return false;
            }
            xSemaphoreTake(notify_, pdMS_TO_TICKS(100));
        }
    }

private:
    SemaphoreHandle_t mutex_ = nullptr;
    SemaphoreHandle_t notify_ = nullptr;
    std::deque<std::string> queue_;
    bool closed_ = true;
};

} // namespace

struct Assistant::Impl {
    Config config;

    BSP::Microphone mic;
    BSP::Speaker speaker;
    WakeWord::Engine wake_engine;

    std::unique_ptr<STT::Client> stt_client;
    std::unique_ptr<LLM::Client> llm_client;
    std::unique_ptr<AstrBot::Client> astrbot_client;
    std::unique_ptr<TTS::Client> tts_client;

    std::map<std::string, AstrBot::ToolHandler> custom_tools;
    SemaphoreHandle_t speak_mutex = nullptr;
    std::deque<std::string> speak_queue;
    std::deque<std::string> text_input_queue;

    Detail::PcmStreamPlayer player;
    SentenceQueue sentence_queue;
    std::vector<LLM::Message> history;

    std::atomic<State> state{State::Stopped};
    std::atomic<bool> running{false};
    std::atomic<bool> mic_paused{false};
    std::atomic<bool> turn_aborted{false};
    std::atomic<int64_t> turn_t0_ms{0};

    SemaphoreHandle_t mic_mutex = nullptr;
    SemaphoreHandle_t turn_start_sem = nullptr;
    SemaphoreHandle_t turn_done_sem = nullptr;
    SemaphoreHandle_t feed_done_sem = nullptr;
    SemaphoreHandle_t tts_exit_sem = nullptr;
    SemaphoreHandle_t main_done_sem = nullptr;

    TaskHandle_t mic_feed_task = nullptr;
    TaskHandle_t tts_worker_task = nullptr;
    TaskHandle_t main_task = nullptr;

    ~Impl() { stop(); }

    [[nodiscard]] esp_err_t start(const Config &cfg)
    {
        stop();
        config = cfg;

        if (const auto status = speaker.init(config.speaker); !BSP::is_ok(status)) {
            ESP_LOGE(TAG, "Speaker init failed: %s", BSP::status_name(status));
            return ESP_FAIL;
        }

        if (const auto status = mic.init(config.mic); !BSP::is_ok(status)) {
            ESP_LOGE(TAG, "Microphone init failed: %s", BSP::status_name(status));
            stop();
            return ESP_FAIL;
        }

        if (const auto err = wake_engine.init(config.wake_word); err != ESP_OK) {
            ESP_LOGE(TAG, "WakeWord engine init failed: %s", esp_err_to_name(err));
            stop();
            return err;
        }

        if (const auto err = sentence_queue.init(); err != ESP_OK) {
            stop();
            return err;
        }

        stt_client = std::make_unique<STT::Client>(config.stt);
        tts_client = std::make_unique<TTS::Client>(config.tts);

        speak_mutex = xSemaphoreCreateMutex();
        if (!speak_mutex) {
            stop();
            return ESP_ERR_NO_MEM;
        }
        speak_queue.clear();
        text_input_queue.clear();

        history.clear();
        if (config.backend == BackendMode::DirectLLM) {
            llm_client = std::make_unique<LLM::Client>(config.llm);
            if (!config.system_prompt.empty()) {
                history.push_back(LLM::Message::system(config.system_prompt));
            }
        } else {
            astrbot_client = std::make_unique<AstrBot::Client>(config.astrbot);
            register_builtin_tools();
            for (const auto &[name, handler] : custom_tools) {
                astrbot_client->register_tool(name, handler);
            }
            astrbot_client->set_speak_callback([this](std::string_view text) {
                push_speak(text);
            });
            if (const auto err = astrbot_client->start(); err != ESP_OK) {
                ESP_LOGE(TAG, "AstrBot client start failed: %s", esp_err_to_name(err));
                stop();
                return err;
            }
        }

        mic_mutex = xSemaphoreCreateMutex();
        turn_start_sem = xSemaphoreCreateBinary();
        turn_done_sem = xSemaphoreCreateBinary();
        feed_done_sem = xSemaphoreCreateBinary();
        tts_exit_sem = xSemaphoreCreateBinary();
        main_done_sem = xSemaphoreCreateBinary();
        if (!mic_mutex || !turn_start_sem || !turn_done_sem || !feed_done_sem || !tts_exit_sem ||
            !main_done_sem) {
            stop();
            return ESP_ERR_NO_MEM;
        }

        running.store(true, std::memory_order_release);
        mic_paused.store(false, std::memory_order_release);
        turn_aborted.store(false, std::memory_order_release);
        state.store(State::IdleListening, std::memory_order_release);

        if (xTaskCreatePinnedToCoreWithCaps(
                &Impl::tts_worker_entry,
                "tts_worker",
                12288,
                this,
                5,
                &tts_worker_task,
                0,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            ESP_LOGE(TAG, "Failed to create tts_worker task (free_internal=%u, free_psram=%u)",
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
            stop();
            return ESP_ERR_NO_MEM;
        }

        if (xTaskCreatePinnedToCoreWithCaps(
                &Impl::mic_feed_entry,
                "mic_feed",
                6144,
                this,
                6,
                &mic_feed_task,
                1,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            ESP_LOGE(TAG, "Failed to create mic_feed task (free_internal=%u, free_psram=%u)",
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
            stop();
            return ESP_ERR_NO_MEM;
        }

        if (xTaskCreatePinnedToCoreWithCaps(
                &Impl::main_loop_entry,
                "voice_main",
                12288,
                this,
                5,
                &main_task,
                0,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            ESP_LOGE(TAG, "Failed to create voice_main task (free_internal=%u, free_psram=%u)",
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
            stop();
            return ESP_ERR_NO_MEM;
        }

        ESP_LOGI(TAG, "VoiceAssistant started (say wake phrase to start conversation)");
        return ESP_OK;
    }

    void stop() noexcept
    {
        running.store(false, std::memory_order_release);
        turn_aborted.store(true, std::memory_order_release);
        player.abort();

        // Interrupt any active AstrBot chat_stream() before waiting for main_task
        if (astrbot_client) {
            astrbot_client->stop();
        }

        // Unblock tts_worker if main_task is already waiting on turn_done_sem
        sentence_queue.close();

        // Wait for upstream producers (main_task, mic_feed_task) first so main_task
        // cannot start a new TTS turn after tts_worker_task has exited.
        if (main_task && main_done_sem) {
            xSemaphoreTake(main_done_sem, portMAX_DELAY);
            main_task = nullptr;
        }
        if (mic_feed_task && feed_done_sem) {
            xSemaphoreTake(feed_done_sem, portMAX_DELAY);
            mic_feed_task = nullptr;
        }

        // Now wake and join downstream tts_worker_task
        if (turn_start_sem) {
            xSemaphoreGive(turn_start_sem);
        }
        if (tts_worker_task && tts_exit_sem) {
            xSemaphoreTake(tts_exit_sem, portMAX_DELAY);
            tts_worker_task = nullptr;
        }

        auto delete_sem = [](SemaphoreHandle_t &s) noexcept {
            if (s) {
                vSemaphoreDelete(s);
                s = nullptr;
            }
        };
        delete_sem(mic_mutex);
        delete_sem(turn_start_sem);
        delete_sem(turn_done_sem);
        delete_sem(feed_done_sem);
        delete_sem(tts_exit_sem);
        delete_sem(main_done_sem);
        delete_sem(speak_mutex);

        astrbot_client.reset();
        speak_queue.clear();
        text_input_queue.clear();

        sentence_queue.deinit();
        wake_engine.deinit();
        mic.deinit();
        speaker.deinit();

        stt_client.reset();
        llm_client.reset();
        tts_client.reset();
        history.clear();
        state.store(State::Stopped, std::memory_order_release);
    }

    void register_builtin_tools()
    {
        if (!astrbot_client) {
            return;
        }

        astrbot_client->register_tool(
            "set_volume",
            [this](std::string_view args_json) -> AstrBot::ToolResult {
                const JsonPtr root{
                    cJSON_ParseWithLength(args_json.data(), args_json.size())};
                if (!root || !cJSON_IsObject(root.get())) {
                    return AstrBot::ToolResult{
                        .ok = false,
                        .result_json = "{}",
                        .error = "invalid json arguments",
                    };
                }
                const cJSON *level_item = cJSON_GetObjectItemCaseSensitive(root.get(), "level");
                if (!cJSON_IsNumber(level_item)) {
                    return AstrBot::ToolResult{
                        .ok = false,
                        .result_json = "{}",
                        .error = "missing numeric field 'level'",
                    };
                }
                const int raw_level = static_cast<int>(level_item->valuedouble);
                const uint8_t clamped = static_cast<uint8_t>(
                    std::clamp(raw_level, 0, static_cast<int>(BSP::SPEAKER_MAX_VOLUME)));
                speaker.set_volume(clamped);
                ESP_LOGI(TAG, "[Tool] set_volume -> %u%%", static_cast<unsigned>(clamped));

                std::array<char, 48> buf{};
                std::snprintf(buf.data(), buf.size(), "{\"volume\":%u}",
                              static_cast<unsigned>(speaker.volume()));
                return AstrBot::ToolResult{
                    .ok = true,
                    .result_json = buf.data(),
                    .error = {},
                };
            });

        astrbot_client->register_tool(
            "get_device_status",
            [this]([[maybe_unused]] std::string_view args_json) -> AstrBot::ToolResult {
                int rssi = 0;
                wifi_ap_record_t ap_info{};
                if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
                    rssi = ap_info.rssi;
                }
                const size_t free_heap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
                const size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
                const int64_t uptime_sec = now_ms() / 1000;

                std::array<char, 192> buf{};
                std::snprintf(buf.data(),
                              buf.size(),
                              "{\"volume\":%u,\"wifi_rssi\":%d,\"free_heap_bytes\":%u,"
                              "\"free_psram_bytes\":%u,\"uptime_sec\":%lld}",
                              static_cast<unsigned>(speaker.volume()),
                              rssi,
                              static_cast<unsigned>(free_heap),
                              static_cast<unsigned>(free_psram),
                              static_cast<long long>(uptime_sec));
                ESP_LOGI(TAG, "[Tool] get_device_status -> %s", buf.data());
                return AstrBot::ToolResult{
                    .ok = true,
                    .result_json = buf.data(),
                    .error = {},
                };
            });
    }

    void push_speak(std::string_view text)
    {
        std::string trimmed = trim_copy(text);
        if (trimmed.empty() || !speak_mutex) {
            return;
        }
        xSemaphoreTake(speak_mutex, portMAX_DELAY);
        if (speak_queue.size() >= MAX_SPEAK_QUEUE_SIZE) {
            speak_queue.pop_front();
        }
        speak_queue.push_back(std::move(trimmed));
        xSemaphoreGive(speak_mutex);
    }

    [[nodiscard]] bool push_text_input(std::string_view text)
    {
        std::string trimmed = trim_copy(text);
        if (trimmed.empty() || !speak_mutex || !running.load(std::memory_order_acquire)) {
            return false;
        }
        xSemaphoreTake(speak_mutex, portMAX_DELAY);
        if (text_input_queue.size() >= MAX_SPEAK_QUEUE_SIZE) {
            text_input_queue.pop_front();
        }
        text_input_queue.push_back(std::move(trimmed));
        xSemaphoreGive(speak_mutex);
        return true;
    }

    [[nodiscard]] bool pop_text_input(std::string &out)
    {
        if (!speak_mutex) {
            return false;
        }
        xSemaphoreTake(speak_mutex, portMAX_DELAY);
        if (text_input_queue.empty()) {
            xSemaphoreGive(speak_mutex);
            return false;
        }
        out = std::move(text_input_queue.front());
        text_input_queue.pop_front();
        xSemaphoreGive(speak_mutex);
        return true;
    }

    [[nodiscard]] bool pop_speak(std::string &out)
    {
        if (!speak_mutex) {
            return false;
        }
        xSemaphoreTake(speak_mutex, portMAX_DELAY);
        if (speak_queue.empty()) {
            xSemaphoreGive(speak_mutex);
            return false;
        }
        out = std::move(speak_queue.front());
        speak_queue.pop_front();
        xSemaphoreGive(speak_mutex);
        return true;
    }

    void speak_proactive(std::string_view text)
    {
        if (text.empty() || !running.load(std::memory_order_acquire)) {
            return;
        }
        ESP_LOGI(TAG, "[Proactive Speak] %.*s", static_cast<int>(text.size()), text.data());
        state.store(State::ThinkingAndSpeaking, std::memory_order_release);
        turn_aborted.store(false, std::memory_order_release);

        if (const auto err =
                player.start(speaker, config.pcm_buffer_bytes, config.pcm_prebuffer_bytes);
            err != ESP_OK) {
            ESP_LOGE(TAG, "PcmStreamPlayer start failed: %s", esp_err_to_name(err));
            return;
        }

        sentence_queue.reset();
        (void)xSemaphoreTake(turn_done_sem, 0);
        xSemaphoreGive(turn_start_sem);

        Detail::SentenceSplitter splitter;
        const auto enqueue_sentence = [&](std::string sentence) {
            sentence_queue.push(std::move(sentence));
        };
        splitter.feed(text, enqueue_sentence);
        splitter.flush(enqueue_sentence);

        sentence_queue.close();
        xSemaphoreTake(turn_done_sem, portMAX_DELAY);
    }

    void pause_mic() noexcept
    {
        mic_paused.store(true, std::memory_order_release);
        if (mic_mutex) {
            xSemaphoreTake(mic_mutex, portMAX_DELAY);
            xSemaphoreGive(mic_mutex);
        }
    }

    void resume_mic(bool flush_transient = true) noexcept
    {
        if (flush_transient) {
            vTaskDelay(pdMS_TO_TICKS(200));
            (void)mic.discard(300);
            wake_engine.reset();
        }
        mic_paused.store(false, std::memory_order_release);
    }

    void play_wake_chime() noexcept
    {
        (void)speaker.play_tone(880, 75);
        (void)speaker.play_silence(25);
        (void)speaker.play_tone(1320, 105);
        (void)speaker.play_silence(40);
    }

    void play_ack_chime() noexcept
    {
        (void)speaker.play_tone(1046, 40);
        (void)speaker.play_silence(20);
    }

    void play_standby_chime() noexcept
    {
        (void)speaker.play_tone(660, 70);
        (void)speaker.play_silence(20);
        (void)speaker.play_tone(440, 95);
        (void)speaker.play_silence(40);
    }

    static void mic_feed_entry(void *arg) { static_cast<Impl *>(arg)->mic_feed_loop(); }
    static void tts_worker_entry(void *arg) { static_cast<Impl *>(arg)->tts_worker_loop(); }
    static void main_loop_entry(void *arg) { static_cast<Impl *>(arg)->main_loop(); }

    void mic_feed_loop()
    {
        const size_t chunk = wake_engine.feed_chunk_samples();
        std::vector<int16_t> pcm_buf(chunk);

        while (running.load(std::memory_order_acquire)) {
            if (mic_paused.load(std::memory_order_acquire)) {
                vTaskDelay(pdMS_TO_TICKS(15));
                continue;
            }

            if (mic_mutex) {
                xSemaphoreTake(mic_mutex, portMAX_DELAY);
            }
            if (!mic_paused.load(std::memory_order_acquire) &&
                running.load(std::memory_order_acquire)) {
                size_t samples_read = 0;
                if (const auto status = mic.read_pcm(pcm_buf, &samples_read, 200);
                    BSP::is_ok(status) && samples_read == chunk) {
                    wake_engine.feed(pcm_buf);
                }
            }
            if (mic_mutex) {
                xSemaphoreGive(mic_mutex);
            }
        }

        xSemaphoreGive(feed_done_sem);
        vTaskDeleteWithCaps(nullptr);
    }

    void tts_worker_loop()
    {
        while (running.load(std::memory_order_acquire)) {
            if (xSemaphoreTake(turn_start_sem, pdMS_TO_TICKS(200)) != pdTRUE) {
                continue;
            }
            if (!running.load(std::memory_order_acquire)) {
                break;
            }

            size_t sentences_spoken = 0;
            size_t total_audio_bytes = 0;
            std::string sentence;

            while (sentence_queue.pop(sentence)) {
                if (turn_aborted.load(std::memory_order_acquire) ||
                    !running.load(std::memory_order_acquire)) {
                    break;
                }
                if (sentence.empty()) {
                    continue;
                }

                ++sentences_spoken;
                ESP_LOGI(TAG, "TTS[%u] -> %s",
                         static_cast<unsigned>(sentences_spoken), sentence.c_str());

                bool first_chunk = true;
                size_t sentence_audio_bytes = 0;
                const esp_err_t err = tts_client->synthesize_stream(
                    sentence,
                    [&](const TTS::StreamEvent &event) -> bool {
                        if (turn_aborted.load(std::memory_order_acquire) ||
                            !running.load(std::memory_order_acquire)) {
                            return false;
                        }
                        switch (event.type) {
                        case TTS::StreamEventType::Audio:
                            if (first_chunk) {
                                first_chunk = false;
                                if (sentences_spoken == 1U) {
                                    const int64_t t0 = turn_t0_ms.load(std::memory_order_acquire);
                                    ESP_LOGI(TAG, "TTS[1] first audio latency: %lld ms (%u bytes)",
                                             static_cast<long long>(now_ms() - t0),
                                             static_cast<unsigned>(event.audio.size()));
                                } else {
                                    ESP_LOGD(TAG, "TTS[%u] first audio chunk (%u bytes)",
                                             static_cast<unsigned>(sentences_spoken),
                                             static_cast<unsigned>(event.audio.size()));
                                }
                            }
                            sentence_audio_bytes += event.audio.size();
                            total_audio_bytes += event.audio.size();
                            return player.push(event.audio);

                        case TTS::StreamEventType::Error:
                            ESP_LOGE(TAG, "TTS[%u] error (http=%d): %.*s",
                                     static_cast<unsigned>(sentences_spoken),
                                     event.http_status,
                                     static_cast<int>(event.error_message.size()),
                                     event.error_message.data());
                            return false;

                        case TTS::StreamEventType::Transcript:
                        case TTS::StreamEventType::Usage:
                        case TTS::StreamEventType::Done:
                            break;
                        }
                        return true;
                    },
                    config.tts_params);

                // Keep PCM16 sample alignment even if a sentence stream aborted on an odd byte
                if ((sentence_audio_bytes & 1U) != 0U &&
                    !turn_aborted.load(std::memory_order_acquire) &&
                    running.load(std::memory_order_acquire)) {
                    constexpr std::array<uint8_t, 1> ZERO_PAD{0};
                    (void)player.push(ZERO_PAD);
                    ++total_audio_bytes;
                }

                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "TTS[%u] synthesize_stream failed: %s",
                             static_cast<unsigned>(sentences_spoken), esp_err_to_name(err));
                }
            }

            if (turn_aborted.load(std::memory_order_acquire) || total_audio_bytes == 0) {
                player.abort();
            } else {
                player.finish_and_wait();
            }

            ESP_LOGI(TAG, "TTS turn complete (%u sentences, %u audio bytes)",
                     static_cast<unsigned>(sentences_spoken),
                     static_cast<unsigned>(total_audio_bytes));
            xSemaphoreGive(turn_done_sem);
        }

        xSemaphoreGive(tts_exit_sem);
        vTaskDeleteWithCaps(nullptr);
    }

    [[nodiscard]] bool capture_utterance(std::vector<int16_t> &out_pcm, uint32_t wait_timeout_ms)
    {
        out_pcm.clear();
        const size_t max_samples =
            (static_cast<size_t>(WakeWord::SAMPLE_RATE) * config.max_speech_ms) / 1000U;
        const size_t min_samples =
            (static_cast<size_t>(WakeWord::SAMPLE_RATE) * config.min_speech_ms) / 1000U;

        bool speech_started = false;
        const int64_t start_time = now_ms();
        WakeWord::FetchFrame frame{};

        while (running.load(std::memory_order_acquire)) {
            const int64_t fetch_t0 = now_ms();
            if (!wake_engine.fetch(frame, 100)) {
                if ((now_ms() - fetch_t0) < 5) {
                    vTaskDelay(pdMS_TO_TICKS(10));
                }
                if (!speech_started &&
                    (now_ms() - start_time) >= static_cast<int64_t>(wait_timeout_ms)) {
                    break;
                }
                continue;
            }

            if (!speech_started) {
                if (frame.vad_speech && frame.volume_dbfs >= config.vad_min_dbfs) {
                    speech_started = true;
                    out_pcm.reserve(std::min<size_t>(max_samples, WakeWord::SAMPLE_RATE * 6U));
                    ESP_LOGI(TAG, "Speech detected (%.1f dBFS), capturing...",
                             static_cast<double>(frame.volume_dbfs));
                    if (!frame.vad_cache.empty()) {
                        out_pcm.insert(out_pcm.end(), frame.vad_cache.begin(), frame.vad_cache.end());
                    }
                    out_pcm.insert(out_pcm.end(), frame.pcm.begin(), frame.pcm.end());
                } else if ((now_ms() - start_time) >= static_cast<int64_t>(wait_timeout_ms)) {
                    break;
                }
            } else {
                out_pcm.insert(out_pcm.end(), frame.pcm.begin(), frame.pcm.end());
                if (!frame.vad_speech) {
                    ESP_LOGI(TAG, "End of speech detected (%u samples, %.2fs)",
                             static_cast<unsigned>(out_pcm.size()),
                             static_cast<double>(out_pcm.size()) / WakeWord::SAMPLE_RATE);
                    break;
                }
                if (out_pcm.size() >= max_samples) {
                    ESP_LOGW(TAG, "Max speech duration reached (%lu ms)",
                             static_cast<unsigned long>(config.max_speech_ms));
                    break;
                }
            }
        }

        if (!speech_started || out_pcm.size() < min_samples) {
            out_pcm.clear();
            return false;
        }
        return true;
    }

    void trim_history()
    {
        const size_t has_system =
            (!history.empty() && history.front().role == LLM::Role::SYSTEM) ? 1U : 0U;
        const size_t max_entries = has_system + (config.max_history_turns * 2U);
        if (history.size() > max_entries) {
            const size_t excess = history.size() - max_entries;
            history.erase(history.begin() + static_cast<std::ptrdiff_t>(has_system),
                          history.begin() + static_cast<std::ptrdiff_t>(has_system + excess));
        }

        if (config.max_history_bytes == 0) {
            return;
        }
        auto dialogue_bytes = [&]() noexcept -> size_t {
            size_t total = 0;
            for (size_t i = has_system; i < history.size(); ++i) {
                total += history[i].content.size();
            }
            return total;
        };
        while (history.size() > has_system + 2U && dialogue_bytes() > config.max_history_bytes) {
            const size_t remove_count = std::min<size_t>(2U, history.size() - has_system);
            history.erase(history.begin() + static_cast<std::ptrdiff_t>(has_system),
                          history.begin() + static_cast<std::ptrdiff_t>(has_system + remove_count));
        }
    }

    [[nodiscard]] bool process_turn(std::vector<int16_t> &pcm)
    {
        const int64_t turn_t0 = now_ms();
        turn_t0_ms.store(turn_t0, std::memory_order_release);

        // 1. Streaming STT
        state.store(State::Transcribing, std::memory_order_release);
        std::string user_text;
        bool stt_printed_header = false;

        const esp_err_t stt_err = stt_client->transcribe_pcm_stream(
            pcm,
            STT::PcmFormat{
                .sample_rate = WakeWord::SAMPLE_RATE,
                .channels = 1,
                .bits_per_sample = 16,
            },
            [&](const STT::StreamEvent &event) -> bool {
                switch (event.type) {
                case STT::StreamEventType::Delta:
                    if (!stt_printed_header) {
                        std::printf("\n[User/STT] ");
                        stt_printed_header = true;
                    }
                    std::fwrite(event.delta.data(), 1, event.delta.size(), stdout);
                    std::fflush(stdout);
                    user_text.append(event.delta.data(), event.delta.size());
                    break;

                case STT::StreamEventType::Error:
                    ESP_LOGE(TAG, "STT stream error (http=%d): %.*s",
                             event.http_status,
                             static_cast<int>(event.delta.size()),
                             event.delta.data());
                    return false;

                case STT::StreamEventType::Usage:
                case STT::StreamEventType::Done:
                    break;
                }
                return running.load(std::memory_order_acquire);
            },
            config.stt_params);

        // Free PCM buffer immediately to keep PSRAM/heap headroom clean
        pcm.clear();
        pcm.shrink_to_fit();

        if (stt_printed_header) {
            std::printf("\n");
            std::fflush(stdout);
        }

        if (stt_err != ESP_OK) {
            ESP_LOGE(TAG, "STT transcribe_pcm_stream failed: %s", esp_err_to_name(stt_err));
            return false;
        }

        user_text = trim_copy(user_text);
        if (user_text.empty()) {
            ESP_LOGW(TAG, "STT returned empty transcript, skipping LLM");
            return false;
        }

        ESP_LOGI(TAG, "STT latency: %lld ms", static_cast<long long>(now_ms() - turn_t0));

        return process_text_turn(user_text, turn_t0);
    }

    [[nodiscard]] bool process_text_turn(std::string_view user_text, int64_t turn_t0)
    {
        if (!running.load(std::memory_order_acquire)) {
            return false;
        }
        // 2. Streaming Backend (LLM/AstrBot) -> Streaming SentenceSplitter -> Concurrent Streaming TTS -> I2S
        state.store(State::ThinkingAndSpeaking, std::memory_order_release);
        turn_aborted.store(false, std::memory_order_release);

        if (const auto err =
                player.start(speaker, config.pcm_buffer_bytes, config.pcm_prebuffer_bytes);
            err != ESP_OK) {
            ESP_LOGE(TAG, "PcmStreamPlayer start failed: %s", esp_err_to_name(err));
            return false;
        }

        sentence_queue.reset();
        (void)xSemaphoreTake(turn_done_sem, 0);
        xSemaphoreGive(turn_start_sem);

        Detail::SentenceSplitter splitter;
        std::string assistant_reply;
        bool assistant_printed_header = false;
        bool first_token_logged = false;

        const auto enqueue_sentence = [&](std::string sentence) {
            sentence_queue.push(std::move(sentence));
        };

        esp_err_t chat_err = ESP_OK;

        if (config.backend == BackendMode::DirectLLM) {
            std::vector<LLM::Message> request_messages = history;
            request_messages.push_back(LLM::Message::user(user_text));

            chat_err = llm_client->chat_stream(
                request_messages,
                [&](const LLM::StreamEvent &event) -> bool {
                    if (!running.load(std::memory_order_acquire)) {
                        return false;
                    }
                    switch (event.type) {
                    case LLM::StreamEventType::Content:
                        if (!first_token_logged) {
                            first_token_logged = true;
                            ESP_LOGI(TAG, "LLM first token latency: %lld ms",
                                     static_cast<long long>(now_ms() - turn_t0));
                        }
                        if (!assistant_printed_header) {
                            std::printf("[Milo/LLM] ");
                            assistant_printed_header = true;
                        }
                        std::fwrite(event.delta.data(), 1, event.delta.size(), stdout);
                        std::fflush(stdout);
                        assistant_reply.append(event.delta.data(), event.delta.size());
                        splitter.feed(event.delta, enqueue_sentence);
                        break;

                    case LLM::StreamEventType::Done:
                        splitter.flush(enqueue_sentence);
                        break;

                    case LLM::StreamEventType::Error:
                        ESP_LOGE(TAG, "LLM stream error (http=%d): %.*s",
                                 event.http_status,
                                 static_cast<int>(event.delta.size()),
                                 event.delta.data());
                        return false;

                    case LLM::StreamEventType::Reasoning:
                    case LLM::StreamEventType::Usage:
                        break;
                    }
                    return true;
                },
                config.llm_params);
        } else {
            chat_err = astrbot_client->chat_stream(
                user_text,
                [&](const AstrBot::StreamEvent &event) -> bool {
                    if (!running.load(std::memory_order_acquire)) {
                        return false;
                    }
                    switch (event.type) {
                    case AstrBot::StreamEventType::Delta:
                        if (!first_token_logged) {
                            first_token_logged = true;
                            ESP_LOGI(TAG, "AstrBot first token latency: %lld ms",
                                     static_cast<long long>(now_ms() - turn_t0));
                        }
                        if (!assistant_printed_header) {
                            std::printf("[Milo/AstrBot] ");
                            assistant_printed_header = true;
                        }
                        std::fwrite(event.text.data(), 1, event.text.size(), stdout);
                        std::fflush(stdout);
                        assistant_reply.append(event.text.data(), event.text.size());
                        splitter.feed(event.text, enqueue_sentence);
                        break;

                    case AstrBot::StreamEventType::Status:
                        ESP_LOGI(TAG, "AstrBot status: %.*s (tool=%.*s)",
                                 static_cast<int>(event.text.size()),
                                 event.text.data(),
                                 static_cast<int>(event.tool.size()),
                                 event.tool.data());
                        break;

                    case AstrBot::StreamEventType::Done:
                        splitter.flush(enqueue_sentence);
                        break;

                    case AstrBot::StreamEventType::Error:
                        ESP_LOGE(TAG, "AstrBot stream error: %.*s",
                                 static_cast<int>(event.text.size()),
                                 event.text.data());
                        return false;
                    }
                    return true;
                });
        }

        if (assistant_printed_header) {
            std::printf("\n");
            std::fflush(stdout);
        }

        if (chat_err != ESP_OK) {
            ESP_LOGE(TAG, "Chat stream failed: %s", esp_err_to_name(chat_err));
            if (assistant_reply.empty()) {
                turn_aborted.store(true, std::memory_order_release);
            } else {
                splitter.flush(enqueue_sentence);
            }
        }

        sentence_queue.close();
        xSemaphoreTake(turn_done_sem, portMAX_DELAY);

        assistant_reply = trim_copy(assistant_reply);
        if (!assistant_reply.empty()) {
            if (config.backend == BackendMode::DirectLLM) {
                history.push_back(LLM::Message::user(user_text));
                history.push_back(LLM::Message::assistant(assistant_reply));
                trim_history();
            }
            return true;
        }
        return false;
    }

    void main_loop()
    {
        // Startup ready chime
        pause_mic();
        play_wake_chime();
        resume_mic(true);

        WakeWord::FetchFrame frame{};
        std::vector<int16_t> speech_pcm;

        while (running.load(std::memory_order_acquire)) {
            state.store(State::IdleListening, std::memory_order_release);
            ESP_LOGI(TAG, "[Idle] Listening for wake word...");

            bool woken = false;
            std::string proactive_text;
            std::string injected_text;
            while (running.load(std::memory_order_acquire) && !woken) {
                if (pop_speak(proactive_text)) {
                    pause_mic();
                    speak_proactive(proactive_text);
                    resume_mic(true);
                    state.store(State::IdleListening, std::memory_order_release);
                    continue;
                }
                if (pop_text_input(injected_text)) {
                    ESP_LOGI(TAG, "[Direct Text] %s", injected_text.c_str());
                    const int64_t t0 = now_ms();
                    turn_t0_ms.store(t0, std::memory_order_release);
                    pause_mic();
                    play_ack_chime();
                    (void)process_text_turn(injected_text, t0);
                    resume_mic(true);
                    state.store(State::IdleListening, std::memory_order_release);
                    continue;
                }
                const int64_t fetch_t0 = now_ms();
                if (!wake_engine.fetch(frame, 100)) {
                    if ((now_ms() - fetch_t0) < 5) {
                        vTaskDelay(pdMS_TO_TICKS(10));
                    }
                    continue;
                }
                if (const auto det = wake_engine.detect_wake_word(frame.pcm); det) {
                    ESP_LOGI(TAG, "Wake word detected! id=%d phrase='%s' prob=%.2f",
                             det->command_id,
                             det->phrase.c_str(),
                             static_cast<double>(det->probability));
                    woken = true;
                }
            }

            if (!running.load(std::memory_order_acquire)) {
                break;
            }

            pause_mic();
            play_wake_chime();
            resume_mic(true);

            bool in_session = true;
            bool is_follow_up = false;

            while (running.load(std::memory_order_acquire) && in_session) {
                state.store(State::ListeningSpeech, std::memory_order_release);
                const uint32_t timeout_ms =
                    is_follow_up ? config.follow_up_timeout_ms : config.listen_timeout_ms;

                ESP_LOGI(TAG, "[%s] Waiting for speech (timeout=%lu ms)...",
                         is_follow_up ? "FollowUp" : "Listening",
                         static_cast<unsigned long>(timeout_ms));

                if (!capture_utterance(speech_pcm, timeout_ms)) {
                    ESP_LOGI(TAG, "No speech detected, returning to wake-word standby");
                    pause_mic();
                    play_standby_chime();
                    resume_mic(true);
                    in_session = false;
                    break;
                }

                pause_mic();
                play_ack_chime();
                const bool turn_ok = process_turn(speech_pcm);
                resume_mic(true);

                if (!turn_ok || config.follow_up_timeout_ms == 0) {
                    in_session = false;
                } else {
                    is_follow_up = true;
                }
            }
        }

        xSemaphoreGive(main_done_sem);
        vTaskDeleteWithCaps(nullptr);
    }
};

Assistant::Assistant() = default;
Assistant::~Assistant() = default;

void Assistant::register_tool(std::string name, AstrBot::ToolHandler handler)
{
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    if (impl_->astrbot_client) {
        impl_->astrbot_client->register_tool(name, handler);
    }
    impl_->custom_tools[std::move(name)] = std::move(handler);
}

bool Assistant::submit_text(std::string_view text)
{
    return impl_ && impl_->push_text_input(text);
}

esp_err_t Assistant::start(const Config &config)
{
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    return impl_->start(config);
}

void Assistant::stop() noexcept
{
    if (impl_) {
        impl_->stop();
    }
}

State Assistant::state() const noexcept
{
    return impl_ ? impl_->state.load(std::memory_order_acquire) : State::Stopped;
}

bool Assistant::is_running() const noexcept
{
    return impl_ && impl_->running.load(std::memory_order_acquire);
}

} // namespace VoiceAssistant
