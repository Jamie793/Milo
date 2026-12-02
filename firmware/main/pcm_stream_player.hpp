#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

#include "bsp.hpp"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

namespace VoiceAssistant::Detail {

struct HeapCapsDeleter {
    void operator()(uint8_t *ptr) const noexcept
    {
        if (ptr) {
            heap_caps_free(ptr);
        }
    }
};
using PsramBufferPtr = std::unique_ptr<uint8_t, HeapCapsDeleter>;

struct InternalStreamStructDeleter {
    void operator()(StaticStreamBuffer_t *ptr) const noexcept
    {
        if (ptr) {
            heap_caps_free(ptr);
        }
    }
};
using InternalStreamStructPtr = std::unique_ptr<StaticStreamBuffer_t, InternalStreamStructDeleter>;

/**
 * @brief PSRAM-backed FreeRTOS StreamBuffer PCM16 player for jitter-free streaming TTS playback.
 *
 * Keeps internal SRAM free for concurrent Wi-Fi + dual TLS (LLM + TTS) connections while
 * sustaining continuous playback across multiple streamed sentences without I2S restarts.
 */
class PcmStreamPlayer {
public:
    PcmStreamPlayer() = default;
    ~PcmStreamPlayer() { stop(true); }

    PcmStreamPlayer(const PcmStreamPlayer &) = delete;
    PcmStreamPlayer &operator=(const PcmStreamPlayer &) = delete;

    [[nodiscard]] esp_err_t start(BSP::Speaker &speaker,
                                  size_t buffer_bytes = 65536,
                                  size_t prebuffer_bytes = 0)
    {
        stop(true);

        if (buffer_bytes < 64U) {
            return ESP_ERR_INVALID_ARG;
        }

        speaker_ = &speaker;
        prebuffer_bytes_ = std::min(prebuffer_bytes, buffer_bytes / 2U);
        finished_.store(false, std::memory_order_release);
        aborted_.store(false, std::memory_order_release);

        auto *raw_buf = static_cast<uint8_t *>(
            heap_caps_malloc(buffer_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!raw_buf) {
            raw_buf = static_cast<uint8_t *>(
                heap_caps_malloc(buffer_bytes, MALLOC_CAP_DEFAULT));
        }
        if (!raw_buf) {
            return ESP_ERR_NO_MEM;
        }
        storage_.reset(raw_buf);

        auto *raw_struct = static_cast<StaticStreamBuffer_t *>(
            heap_caps_malloc(sizeof(StaticStreamBuffer_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (!raw_struct) {
            storage_.reset();
            return ESP_ERR_NO_MEM;
        }
        stream_struct_.reset(raw_struct);

        stream_buf_ =
            xStreamBufferCreateStatic(buffer_bytes, 1, storage_.get(), stream_struct_.get());
        if (!stream_buf_) {
            stream_struct_.reset();
            storage_.reset();
            return ESP_ERR_NO_MEM;
        }

        done_sem_ = xSemaphoreCreateBinary();
        if (!done_sem_) {
            vStreamBufferDelete(stream_buf_);
            stream_buf_ = nullptr;
            stream_struct_.reset();
            storage_.reset();
            return ESP_ERR_NO_MEM;
        }

        const BaseType_t ok = xTaskCreatePinnedToCore(
            &PcmStreamPlayer::playback_task_entry, "pcm_play", 6144, this, 7, &task_, 1);
        if (ok != pdPASS) {
            vSemaphoreDelete(done_sem_);
            done_sem_ = nullptr;
            vStreamBufferDelete(stream_buf_);
            stream_buf_ = nullptr;
            stream_struct_.reset();
            storage_.reset();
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

    void finish_and_wait() noexcept { stop(false); }
    void abort() noexcept { stop(true); }

private:
    static void playback_task_entry(void *arg)
    {
        static_cast<PcmStreamPlayer *>(arg)->playback_loop();
    }

    void playback_loop()
    {
        if (prebuffer_bytes_ > 0) {
            while (!aborted_.load(std::memory_order_acquire) &&
                   !finished_.load(std::memory_order_acquire) &&
                   xStreamBufferBytesAvailable(stream_buf_) < prebuffer_bytes_) {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
        }

        std::optional<uint8_t> pending_byte;

        while (!aborted_.load(std::memory_order_acquire)) {
            const size_t received = xStreamBufferReceive(
                stream_buf_, raw_chunk_.data(), raw_chunk_.size(), pdMS_TO_TICKS(40));
            if (received == 0) {
                if (finished_.load(std::memory_order_acquire)) {
                    break;
                }
                continue;
            }

            size_t idx = 0;
            size_t out_samples = 0;
            if (pending_byte) {
                pcm_chunk_[out_samples++] = static_cast<int16_t>(
                    static_cast<uint16_t>(*pending_byte) |
                    (static_cast<uint16_t>(raw_chunk_[0]) << 8U));
                pending_byte.reset();
                idx = 1;
            }

            while (idx + 1U < received) {
                pcm_chunk_[out_samples++] = static_cast<int16_t>(
                    static_cast<uint16_t>(raw_chunk_[idx]) |
                    (static_cast<uint16_t>(raw_chunk_[idx + 1U]) << 8U));
                idx += 2U;
            }
            if (idx < received) {
                pending_byte = raw_chunk_[idx];
            }

            if (out_samples > 0) {
                if (!BSP::is_ok(speaker_->write_pcm(std::span{pcm_chunk_.data(), out_samples}))) {
                    aborted_.store(true, std::memory_order_release);
                    break;
                }
            }
        }

        if (!aborted_.load(std::memory_order_acquire)) {
            (void)speaker_->play_silence(150);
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
        stream_struct_.reset();
        storage_.reset();
        speaker_ = nullptr;
    }

    BSP::Speaker *speaker_ = nullptr;
    PsramBufferPtr storage_;
    InternalStreamStructPtr stream_struct_;
    StreamBufferHandle_t stream_buf_ = nullptr;
    SemaphoreHandle_t done_sem_ = nullptr;
    TaskHandle_t task_ = nullptr;
    size_t prebuffer_bytes_ = 0;
    std::array<uint8_t, 1024> raw_chunk_{};
    std::array<int16_t, 513> pcm_chunk_{};
    std::atomic<bool> finished_{false};
    std::atomic<bool> aborted_{false};
};

} // namespace VoiceAssistant::Detail
