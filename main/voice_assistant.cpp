#include "voice_assistant.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <deque>
#include <utility>
#include <vector>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "pcm_stream_player.hpp"
#include "sentence_splitter.hpp"

namespace VoiceAssistant {

namespace {

constexpr const char *TAG = "voice_assistant";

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
    std::unique_ptr<TTS::Client> tts_client;

    Detail::PcmStreamPlayer player;
    SentenceQueue sentence_queue;
    std::vector<LLM::Message> history;

    std::atomic<State> state{State::Stopped};
    std::atomic<bool> running{false};
    std::atomic<bool> mic_paused{false};
    std::atomic<bool> mic_paused_ack{false};
    std::atomic<bool> turn_aborted{false};
    std::atomic<int64_t> turn_t0_ms{0};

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
        llm_client = std::make_unique<LLM::Client>(config.llm);
        tts_client = std::make_unique<TTS::Client>(config.tts);

        history.clear();
        if (!config.system_prompt.empty()) {
            history.push_back(LLM::Message::system(config.system_prompt));
        }

        turn_start_sem = xSemaphoreCreateBinary();
        turn_done_sem = xSemaphoreCreateBinary();
        feed_done_sem = xSemaphoreCreateBinary();
        tts_exit_sem = xSemaphoreCreateBinary();
        main_done_sem = xSemaphoreCreateBinary();
        if (!turn_start_sem || !turn_done_sem || !feed_done_sem || !tts_exit_sem || !main_done_sem) {
            stop();
            return ESP_ERR_NO_MEM;
        }

        running.store(true, std::memory_order_release);
        mic_paused.store(false, std::memory_order_release);
        mic_paused_ack.store(false, std::memory_order_release);
        turn_aborted.store(false, std::memory_order_release);
        state.store(State::IdleListening, std::memory_order_release);

        if (xTaskCreatePinnedToCore(
                &Impl::tts_worker_entry, "tts_worker", 12288, this, 5, &tts_worker_task, 0) != pdPASS) {
            stop();
            return ESP_ERR_NO_MEM;
        }

        if (xTaskCreatePinnedToCore(
                &Impl::mic_feed_entry, "mic_feed", 4096, this, 6, &mic_feed_task, 1) != pdPASS) {
            stop();
            return ESP_ERR_NO_MEM;
        }

        if (xTaskCreatePinnedToCore(
                &Impl::main_loop_entry, "voice_main", 12288, this, 5, &main_task, 0) != pdPASS) {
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
        sentence_queue.close();
        player.abort();

        if (turn_start_sem) {
            xSemaphoreGive(turn_start_sem);
        }

        if (main_task && main_done_sem) {
            xSemaphoreTake(main_done_sem, portMAX_DELAY);
            main_task = nullptr;
        }
        if (mic_feed_task && feed_done_sem) {
            xSemaphoreTake(feed_done_sem, portMAX_DELAY);
            mic_feed_task = nullptr;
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
        delete_sem(turn_start_sem);
        delete_sem(turn_done_sem);
        delete_sem(feed_done_sem);
        delete_sem(tts_exit_sem);
        delete_sem(main_done_sem);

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

    void pause_mic() noexcept
    {
        mic_paused.store(true, std::memory_order_release);
        while (running.load(std::memory_order_acquire) &&
               !mic_paused_ack.load(std::memory_order_acquire)) {
            vTaskDelay(pdMS_TO_TICKS(5));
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
                mic_paused_ack.store(true, std::memory_order_release);
                vTaskDelay(pdMS_TO_TICKS(15));
                continue;
            }
            mic_paused_ack.store(false, std::memory_order_release);

            size_t samples_read = 0;
            if (const auto status = mic.read_pcm(pcm_buf, &samples_read, 200);
                BSP::is_ok(status) && samples_read == chunk) {
                wake_engine.feed(pcm_buf);
            }
        }

        mic_paused_ack.store(true, std::memory_order_release);
        xSemaphoreGive(feed_done_sem);
        vTaskDelete(nullptr);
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
        vTaskDelete(nullptr);
    }

    [[nodiscard]] bool capture_utterance(std::vector<int16_t> &out_pcm, uint32_t wait_timeout_ms)
    {
        out_pcm.clear();
        const size_t max_samples =
            (static_cast<size_t>(WakeWord::SAMPLE_RATE) * config.max_speech_ms) / 1000U;
        const size_t min_samples =
            (static_cast<size_t>(WakeWord::SAMPLE_RATE) * config.min_speech_ms) / 1000U;

        out_pcm.reserve(std::min<size_t>(max_samples, WakeWord::SAMPLE_RATE * 6U));

        bool speech_started = false;
        const int64_t start_time = now_ms();
        WakeWord::FetchFrame frame{};

        while (running.load(std::memory_order_acquire)) {
            if (!wake_engine.fetch(frame, 100)) {
                if (!speech_started &&
                    (now_ms() - start_time) >= static_cast<int64_t>(wait_timeout_ms)) {
                    break;
                }
                continue;
            }

            if (!speech_started) {
                if (frame.vad_speech && frame.volume_dbfs >= config.vad_min_dbfs) {
                    speech_started = true;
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

        // 2. Streaming LLM -> Streaming SentenceSplitter -> Concurrent Streaming TTS -> I2S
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

        std::vector<LLM::Message> request_messages = history;
        request_messages.push_back(LLM::Message::user(user_text));

        Detail::SentenceSplitter splitter;
        std::string assistant_reply;
        bool assistant_printed_header = false;
        bool first_token_logged = false;

        const auto enqueue_sentence = [&](std::string sentence) {
            sentence_queue.push(std::move(sentence));
        };

        const esp_err_t llm_err = llm_client->chat_stream(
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

        if (assistant_printed_header) {
            std::printf("\n");
            std::fflush(stdout);
        }

        if (llm_err != ESP_OK) {
            ESP_LOGE(TAG, "LLM chat_stream failed: %s", esp_err_to_name(llm_err));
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
            history.push_back(LLM::Message::user(user_text));
            history.push_back(LLM::Message::assistant(assistant_reply));
            trim_history();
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
            while (running.load(std::memory_order_acquire) && !woken) {
                if (!wake_engine.fetch(frame, 100)) {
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
        vTaskDelete(nullptr);
    }
};

Assistant::Assistant() = default;
Assistant::~Assistant() = default;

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
