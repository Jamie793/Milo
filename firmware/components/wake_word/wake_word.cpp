#include "wake_word.hpp"

#include <algorithm>
#include <memory>

#include "esp_afe_config.h"
#include "esp_afe_sr_iface.h"
#include "esp_afe_sr_models.h"
#include "esp_log.h"
#include "esp_mn_iface.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "freertos/FreeRTOS.h"
#include "model_path.h"

namespace WakeWord {

namespace {

constexpr const char *TAG = "wake_word";

struct AfeConfigDeleter {
    void operator()(afe_config_t *cfg) const noexcept
    {
        if (cfg) {
            afe_config_free(cfg);
        }
    }
};
using AfeConfigPtr = std::unique_ptr<afe_config_t, AfeConfigDeleter>;

[[nodiscard]] const esp_afe_sr_iface_t *as_afe_iface(const void *ptr) noexcept
{
    return static_cast<const esp_afe_sr_iface_t *>(ptr);
}

[[nodiscard]] esp_afe_sr_data_t *as_afe_data(void *ptr) noexcept
{
    return static_cast<esp_afe_sr_data_t *>(ptr);
}

[[nodiscard]] const esp_mn_iface_t *as_mn_iface(const void *ptr) noexcept
{
    return static_cast<const esp_mn_iface_t *>(ptr);
}

[[nodiscard]] model_iface_data_t *as_mn_data(void *ptr) noexcept
{
    return static_cast<model_iface_data_t *>(ptr);
}

[[nodiscard]] srmodel_list_t *as_models(void *ptr) noexcept
{
    return static_cast<srmodel_list_t *>(ptr);
}

} // namespace

Engine::~Engine()
{
    deinit();
}

esp_err_t Engine::init(const Config &config)
{
    deinit();

    if (config.wake_phrases.empty()) {
        ESP_LOGE(TAG, "Wake phrase list cannot be empty");
        return ESP_ERR_INVALID_ARG;
    }

    models_ = esp_srmodel_init(config.model_partition.c_str());
    if (!models_) {
        ESP_LOGE(TAG, "Failed to load ESP-SR models from partition '%s'",
                 config.model_partition.c_str());
        return ESP_ERR_NOT_FOUND;
    }

    AfeConfigPtr afe_cfg{
        afe_config_init("M", as_models(models_), AFE_TYPE_SR, AFE_MODE_LOW_COST)};
    if (!afe_cfg) {
        ESP_LOGE(TAG, "afe_config_init failed");
        deinit();
        return ESP_ERR_NO_MEM;
    }

    // 关闭回声消除（AEC），当前为单麦且无参考播放通道输入
    afe_cfg->aec_init = false;
    // 关闭语音增强（SE），单麦场景无需麦克风阵列处理
    afe_cfg->se_init = false;
    // 关闭 WakeNet 内置唤醒词引擎（后续由 MultiNet 自定义唤醒词接管）
    afe_cfg->wakenet_init = false;
    // 是否启用噪声抑制（NS）
    afe_cfg->ns_init = config.enable_ns;
    // 启用语音活动检测（VAD）
    afe_cfg->vad_init = true;
    // 设置 VAD 检测模式为 VAD_MODE_2
    afe_cfg->vad_mode = VAD_MODE_2;
    // 设置判定为有效语音的最小持续时长（ms）
    afe_cfg->vad_min_speech_ms = config.vad_min_speech_ms;
    // 设置判定语音结束的最小静音/噪声持续时长（ms）
    afe_cfg->vad_min_noise_ms = config.vad_min_noise_ms;
    // 设置首帧语音前的缓存延迟时长（ms），用于保留说话起始音频
    afe_cfg->vad_delay_ms = config.vad_delay_ms;
    // 启用自动增益控制（AGC）
    afe_cfg->agc_init = true;
    // 设置 AGC 模式为 WebRTC AGC
    afe_cfg->agc_mode = AFE_AGC_MODE_WEBRTC;
    // 设置 AFE 内存分配策略为优先使用 PSRAM
    afe_cfg->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    // 设置 AFE 内部处理任务绑定的 CPU 核心
    afe_cfg->afe_perferred_core = config.afe_core;
    // 设置 AFE 内部处理任务的 FreeRTOS 优先级
    afe_cfg->afe_perferred_priority = config.afe_priority;
    // 设置 AFE 内部环形缓冲区大小（可缓存的音频帧数）
    afe_cfg->afe_ringbuf_size = 50;

    const esp_afe_sr_iface_t *afe = esp_afe_handle_from_config(afe_cfg.get());
    if (!afe) {
        ESP_LOGE(TAG, "esp_afe_handle_from_config returned null");
        deinit();
        return ESP_FAIL;
    }
    afe_iface_ = afe;

    esp_afe_sr_data_t *afe_data = afe->create_from_config(afe_cfg.get());
    if (!afe_data) {
        ESP_LOGE(TAG, "Failed to create AFE instance");
        deinit();
        return ESP_ERR_NO_MEM;
    }
    afe_data_ = afe_data;

    feed_chunk_samples_ = static_cast<size_t>(afe->get_feed_chunksize(afe_data));
    fetch_chunk_samples_ = static_cast<size_t>(afe->get_fetch_chunksize(afe_data));
    ESP_LOGI(TAG, "AFE initialized (feed=%u samples, fetch=%u samples, rate=%d Hz)",
             static_cast<unsigned>(feed_chunk_samples_),
             static_cast<unsigned>(fetch_chunk_samples_),
             afe->get_samp_rate(afe_data));

    char *mn_name = esp_srmodel_filter(as_models(models_), ESP_MN_PREFIX, ESP_MN_CHINESE);
    if (!mn_name) {
        ESP_LOGE(TAG, "Chinese MultiNet model not found in '%s' partition",
                 config.model_partition.c_str());
        deinit();
        return ESP_ERR_NOT_FOUND;
    }

    const esp_mn_iface_t *mn = esp_mn_handle_from_name(mn_name);
    if (!mn) {
        ESP_LOGE(TAG, "esp_mn_handle_from_name('%s') returned null", mn_name);
        deinit();
        return ESP_FAIL;
    }
    mn_iface_ = mn;

    model_iface_data_t *mn_data = mn->create(mn_name, DEFAULT_MN_DURATION_MS);
    if (!mn_data) {
        ESP_LOGE(TAG, "Failed to create MultiNet instance '%s'", mn_name);
        deinit();
        return ESP_ERR_NO_MEM;
    }
    mn_data_ = mn_data;

    if (mn->switch_loader_mode) {
        mn->switch_loader_mode(mn_data, ESP_MN_LOAD_FROM_PSRAM);
    }
    if (mn->set_det_threshold) {
        mn->set_det_threshold(mn_data, config.det_threshold);
    }

    if (const auto err = esp_mn_commands_alloc(mn, mn_data); err != ESP_OK) {
        ESP_LOGE(TAG, "esp_mn_commands_alloc failed: %s", esp_err_to_name(err));
        deinit();
        return err;
    }
    mn_commands_allocated_ = true;

    (void)esp_mn_commands_clear();
    for (const auto &phrase : config.wake_phrases) {
        if (const auto err = esp_mn_commands_add(phrase.id, phrase.pinyin.c_str()); err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to add wake phrase [%d] '%s': %s",
                     phrase.id, phrase.pinyin.c_str(), esp_err_to_name(err));
            deinit();
            return err;
        }
    }

    if (esp_mn_error_t *mn_err = esp_mn_commands_update(); mn_err && mn_err->num > 0) {
        for (int i = 0; i < mn_err->num; ++i) {
            if (mn_err->phrases && mn_err->phrases[i]) {
                ESP_LOGW(TAG, "MultiNet rejected phrase [%d]: '%s'",
                         mn_err->phrases[i]->command_id,
                         mn_err->phrases[i]->string ? mn_err->phrases[i]->string : "");
            }
        }
        if (static_cast<size_t>(mn_err->num) >= config.wake_phrases.size()) {
            ESP_LOGE(TAG, "All wake phrases were rejected by MultiNet");
            deinit();
            return ESP_ERR_INVALID_ARG;
        }
    }

    mn_chunk_samples_ = static_cast<size_t>(mn->get_samp_chunksize(mn_data));
    mn_accum_buf_.clear();
    mn_accum_buf_.reserve(mn_chunk_samples_ * 2U);

    ESP_LOGI(TAG, "MultiNet '%s' ready (chunk=%u samples, threshold=%.2f, phrases=%u)",
             mn_name,
             static_cast<unsigned>(mn_chunk_samples_),
             static_cast<double>(config.det_threshold),
             static_cast<unsigned>(config.wake_phrases.size()));
    return ESP_OK;
}

void Engine::deinit() noexcept
{
    if (mn_commands_allocated_) {
        (void)esp_mn_commands_free();
        mn_commands_allocated_ = false;
    }
    if (mn_data_ && mn_iface_) {
        as_mn_iface(mn_iface_)->destroy(as_mn_data(mn_data_));
        mn_data_ = nullptr;
    }
    mn_iface_ = nullptr;

    if (afe_data_ && afe_iface_) {
        as_afe_iface(afe_iface_)->destroy(as_afe_data(afe_data_));
        afe_data_ = nullptr;
    }
    afe_iface_ = nullptr;

    if (models_) {
        esp_srmodel_deinit(as_models(models_));
        models_ = nullptr;
    }

    feed_chunk_samples_ = 0;
    fetch_chunk_samples_ = 0;
    mn_chunk_samples_ = 0;
    mn_accum_buf_.clear();
}

void Engine::feed(std::span<const int16_t> samples) noexcept
{
    if (!afe_data_ || !afe_iface_ || samples.size() < feed_chunk_samples_) {
        return;
    }
    as_afe_iface(afe_iface_)->feed(as_afe_data(afe_data_), samples.data());
}

bool Engine::fetch(FetchFrame &out_frame, uint32_t timeout_ms) noexcept
{
    out_frame = {};
    if (!afe_data_ || !afe_iface_) {
        return false;
    }

    const auto *afe = as_afe_iface(afe_iface_);
    afe_fetch_result_t *res = afe->fetch_with_delay(as_afe_data(afe_data_), pdMS_TO_TICKS(timeout_ms));
    if (!res || res->ret_value == ESP_FAIL || !res->data || res->data_size <= 0) {
        return false;
    }

    const size_t pcm_samples = static_cast<size_t>(res->data_size) / sizeof(int16_t);
    out_frame.pcm = std::span<const int16_t>{res->data, pcm_samples};
    if (res->vad_cache && res->vad_cache_size > 0) {
        const size_t cache_samples = static_cast<size_t>(res->vad_cache_size) / sizeof(int16_t);
        out_frame.vad_cache = std::span<const int16_t>{res->vad_cache, cache_samples};
    }
    out_frame.vad_speech = (res->vad_state == VAD_SPEECH);
    out_frame.volume_dbfs = res->data_volume;
    return true;
}

std::optional<Detection> Engine::detect_wake_word(std::span<const int16_t> afe_pcm)
{
    if (!mn_data_ || !mn_iface_ || mn_chunk_samples_ == 0 || afe_pcm.empty()) {
        return std::nullopt;
    }

    const auto *mn = as_mn_iface(mn_iface_);
    model_iface_data_t *mn_data = as_mn_data(mn_data_);
    mn_accum_buf_.insert(mn_accum_buf_.end(), afe_pcm.begin(), afe_pcm.end());

    size_t consumed = 0;
    std::optional<Detection> detected;

    while (mn_accum_buf_.size() - consumed >= mn_chunk_samples_) {
        int16_t *chunk_ptr = mn_accum_buf_.data() + consumed;
        const esp_mn_state_t state = mn->detect(mn_data, chunk_ptr);
        consumed += mn_chunk_samples_;

        if (state == ESP_MN_STATE_DETECTED) {
            if (esp_mn_results_t *res = mn->get_results(mn_data); res && res->num > 0) {
                Detection det;
                det.command_id = res->command_id[0];
                det.probability = res->prob[0];
                if (res->string[0] != '\0') {
                    det.phrase = res->string;
                }
                detected = std::move(det);
            }
            mn->clean(mn_data);
            mn_accum_buf_.clear();
            return detected;
        }

        if (state == ESP_MN_STATE_TIMEOUT) {
            mn->clean(mn_data);
        }
    }

    if (consumed > 0) {
        mn_accum_buf_.erase(mn_accum_buf_.begin(),
                            mn_accum_buf_.begin() + static_cast<std::ptrdiff_t>(consumed));
    }

    return std::nullopt;
}

void Engine::reset() noexcept
{
    if (afe_data_ && afe_iface_) {
        const auto *afe = as_afe_iface(afe_iface_);
        esp_afe_sr_data_t *afe_data = as_afe_data(afe_data_);
        if (afe->reset_buffer) {
            afe->reset_buffer(afe_data);
        }
        if (afe->reset_vad) {
            afe->reset_vad(afe_data);
        }
    }
    reset_wake_detector();
}

void Engine::reset_wake_detector() noexcept
{
    if (mn_data_ && mn_iface_) {
        as_mn_iface(mn_iface_)->clean(as_mn_data(mn_data_));
    }
    mn_accum_buf_.clear();
}

} // namespace WakeWord
