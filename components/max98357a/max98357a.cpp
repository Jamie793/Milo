#include "max98357a.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"

namespace MAX98357A {

namespace {

constexpr const char *TAG = "MAX98357A";
constexpr size_t PCM_CHUNK_SAMPLES = 256;
constexpr int32_t VOLUME_SCALE_SHIFT = 15;
constexpr int32_t VOLUME_SCALE_ONE = 1 << VOLUME_SCALE_SHIFT;
constexpr float TWO_PI = 6.28318530717958647692f;
constexpr float TONE_PEAK_AMPLITUDE = 16000.0f;
constexpr uint32_t TONE_FADE_MS = 10;

[[nodiscard]] constexpr int32_t volume_to_gain_q15(uint8_t volume) noexcept
{
    if (volume == 0) {
        return 0;
    }
    if (volume >= MAX_VOLUME) {
        return VOLUME_SCALE_ONE;
    }
    // 平方律映射，更贴近人耳对数听感，同时避免浮点开销
    const uint32_t v = static_cast<uint32_t>(volume);
    return static_cast<int32_t>((v * v * static_cast<uint32_t>(VOLUME_SCALE_ONE)) /
                                (static_cast<uint32_t>(MAX_VOLUME) * MAX_VOLUME));
}

[[nodiscard]] constexpr size_t channels_for_slot_mode(i2s_slot_mode_t slot_mode) noexcept
{
    return (slot_mode == I2S_SLOT_MODE_STEREO) ? 2U : 1U;
}

[[nodiscard]] i2s_std_slot_config_t make_slot_config(i2s_slot_mode_t slot_mode) noexcept
{
    i2s_std_slot_config_t slot_cfg =
        I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, slot_mode);
    slot_cfg.slot_mask =
        (slot_mode == I2S_SLOT_MODE_STEREO) ? I2S_STD_SLOT_BOTH : I2S_STD_SLOT_LEFT;
    return slot_cfg;
}

} // namespace

Speaker::~Speaker()
{
    deinit();
}

Speaker::Speaker(Speaker &&other) noexcept
    : config_(other.config_)
    , tx_handle_(std::exchange(other.tx_handle_, nullptr))
    , enabled_(std::exchange(other.enabled_, false))
    , sd_configured_(std::exchange(other.sd_configured_, false))
    , muted_(other.muted_)
    , volume_(other.volume_)
{
}

Speaker &Speaker::operator=(Speaker &&other) noexcept
{
    if (this != &other) {
        deinit();
        config_ = other.config_;
        tx_handle_ = std::exchange(other.tx_handle_, nullptr);
        enabled_ = std::exchange(other.enabled_, false);
        sd_configured_ = std::exchange(other.sd_configured_, false);
        muted_ = other.muted_;
        volume_ = other.volume_;
    }
    return *this;
}

esp_err_t Speaker::init(const Config &config)
{
    if (config.sample_rate == 0 || config.bclk_gpio == GPIO_NUM_NC ||
        config.ws_gpio == GPIO_NUM_NC || config.dout_gpio == GPIO_NUM_NC) {
        ESP_LOGE(TAG, "Invalid MAX98357A configuration");
        return ESP_ERR_INVALID_ARG;
    }

    deinit();

    config_ = config;
    volume_ = std::min(config.volume, MAX_VOLUME);
    muted_ = false;

    if (config_.sd_gpio != GPIO_NUM_NC) {
        const gpio_config_t io_cfg{
            .pin_bit_mask = 1ULL << static_cast<uint32_t>(config_.sd_gpio),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        if (const auto err = gpio_config(&io_cfg); err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to configure SD GPIO %d: %s",
                     static_cast<int>(config_.sd_gpio), esp_err_to_name(err));
            return err;
        }
        sd_configured_ = true;
        // I2S 时钟稳定前先关断功放，避免上电爆音
        (void)set_sd_level(false);
    }

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(config_.i2s_port, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = config_.dma_desc_num;
    chan_cfg.dma_frame_num = config_.dma_frame_num;
    chan_cfg.auto_clear = true;

    if (const auto err = i2s_new_channel(&chan_cfg, &tx_handle_, nullptr); err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        deinit();
        return err;
    }

    i2s_std_config_t std_cfg{};
    std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(config_.sample_rate);
    std_cfg.slot_cfg = make_slot_config(config_.slot_mode);
    std_cfg.gpio_cfg = {
        .mclk = I2S_GPIO_UNUSED,
        .bclk = config_.bclk_gpio,
        .ws = config_.ws_gpio,
        .dout = config_.dout_gpio,
        .din = I2S_GPIO_UNUSED,
        .invert_flags = {
            .mclk_inv = false,
            .bclk_inv = false,
            .ws_inv = false,
        },
    };

    if (const auto err = i2s_channel_init_std_mode(tx_handle_, &std_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_init_std_mode failed: %s", esp_err_to_name(err));
        deinit();
        return err;
    }

    if (const auto err = i2s_channel_enable(tx_handle_); err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_enable failed: %s", esp_err_to_name(err));
        deinit();
        return err;
    }
    enabled_ = true;

    if (const auto err = set_sd_level(true); err != ESP_OK) {
        deinit();
        return err;
    }

    ESP_LOGI(TAG,
             "Initialized MAX98357A on I2S%d (BCLK=IO%d, LRC=IO%d, DIN=IO%d, SD=%d, %luHz, %s, vol=%u%%)",
             static_cast<int>(config_.i2s_port),
             static_cast<int>(config_.bclk_gpio),
             static_cast<int>(config_.ws_gpio),
             static_cast<int>(config_.dout_gpio),
             static_cast<int>(config_.sd_gpio),
             static_cast<unsigned long>(config_.sample_rate),
             (config_.slot_mode == I2S_SLOT_MODE_STEREO) ? "stereo" : "mono",
             static_cast<unsigned>(volume_));
    return ESP_OK;
}

void Speaker::deinit() noexcept
{
    if (sd_configured_) {
        (void)set_sd_level(false);
    }
    if (tx_handle_) {
        if (enabled_) {
            i2s_channel_disable(tx_handle_);
            enabled_ = false;
        }
        i2s_del_channel(tx_handle_);
        tx_handle_ = nullptr;
    }
    if (sd_configured_) {
        gpio_reset_pin(config_.sd_gpio);
        sd_configured_ = false;
    }
    muted_ = false;
}

esp_err_t Speaker::set_sample_rate(uint32_t sample_rate, i2s_slot_mode_t slot_mode)
{
    if (!tx_handle_) {
        return ESP_ERR_INVALID_STATE;
    }
    if (sample_rate == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (sample_rate == config_.sample_rate && slot_mode == config_.slot_mode) {
        return ESP_OK;
    }

    if (enabled_) {
        if (const auto err = i2s_channel_disable(tx_handle_); err != ESP_OK) {
            return err;
        }
        enabled_ = false;
    }

    const i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    const i2s_std_slot_config_t slot_cfg = make_slot_config(slot_mode);

    if (const auto err = i2s_channel_reconfig_std_clock(tx_handle_, &clk_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to reconfigure I2S clock to %luHz: %s",
                 static_cast<unsigned long>(sample_rate), esp_err_to_name(err));
        return err;
    }
    if (const auto err = i2s_channel_reconfig_std_slot(tx_handle_, &slot_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to reconfigure I2S slot: %s", esp_err_to_name(err));
        return err;
    }
    if (const auto err = i2s_channel_enable(tx_handle_); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to re-enable I2S channel: %s", esp_err_to_name(err));
        return err;
    }

    enabled_ = true;
    config_.sample_rate = sample_rate;
    config_.slot_mode = slot_mode;
    return ESP_OK;
}

void Speaker::set_volume(uint8_t volume) noexcept
{
    volume_ = std::min(volume, MAX_VOLUME);
}

esp_err_t Speaker::set_mute(bool mute)
{
    if (!tx_handle_) {
        return ESP_ERR_INVALID_STATE;
    }
    muted_ = mute;
    return set_sd_level(!mute);
}

esp_err_t Speaker::write_pcm(std::span<const int16_t> samples,
                             size_t *bytes_written,
                             uint32_t timeout_ms)
{
    if (bytes_written) {
        *bytes_written = 0;
    }
    if (!tx_handle_ || !enabled_) {
        return ESP_ERR_INVALID_STATE;
    }
    if (samples.empty()) {
        return ESP_OK;
    }

    const TickType_t timeout_ticks = pdMS_TO_TICKS(timeout_ms);
    const int32_t gain_q15 = muted_ ? 0 : volume_to_gain_q15(volume_);

    if (gain_q15 == VOLUME_SCALE_ONE) {
        size_t written = 0;
        const auto err = i2s_channel_write(tx_handle_,
                                           samples.data(),
                                           samples.size_bytes(),
                                           &written,
                                           timeout_ticks);
        if (bytes_written) {
            *bytes_written = written;
        }
        return err;
    }

    std::array<int16_t, PCM_CHUNK_SAMPLES> scaled_buf{};
    size_t offset = 0;
    size_t total_written = 0;

    while (offset < samples.size()) {
        const size_t chunk = std::min(scaled_buf.size(), samples.size() - offset);
        if (gain_q15 == 0) {
            std::fill_n(scaled_buf.begin(), chunk, int16_t{0});
        } else {
            for (size_t i = 0; i < chunk; ++i) {
                const int32_t scaled =
                    (static_cast<int32_t>(samples[offset + i]) * gain_q15) >> VOLUME_SCALE_SHIFT;
                scaled_buf[i] = static_cast<int16_t>(
                    std::clamp<int32_t>(scaled,
                                        std::numeric_limits<int16_t>::min(),
                                        std::numeric_limits<int16_t>::max()));
            }
        }

        size_t written = 0;
        const auto err = i2s_channel_write(tx_handle_,
                                           scaled_buf.data(),
                                           chunk * sizeof(int16_t),
                                           &written,
                                           timeout_ticks);
        total_written += written;
        if (err != ESP_OK) {
            if (bytes_written) {
                *bytes_written = total_written;
            }
            return err;
        }
        offset += chunk;
    }

    if (bytes_written) {
        *bytes_written = total_written;
    }
    return ESP_OK;
}

esp_err_t Speaker::play_silence(uint32_t duration_ms, uint32_t timeout_ms)
{
    if (!tx_handle_ || !enabled_) {
        return ESP_ERR_INVALID_STATE;
    }
    if (duration_ms == 0) {
        return ESP_OK;
    }

    const size_t channels = channels_for_slot_mode(config_.slot_mode);
    const size_t total_samples =
        (static_cast<size_t>(config_.sample_rate) * duration_ms / 1000U) * channels;
    constexpr std::array<int16_t, PCM_CHUNK_SAMPLES> SILENCE_BUF{};

    size_t remaining = total_samples;
    while (remaining > 0) {
        const size_t chunk = std::min(remaining, SILENCE_BUF.size());
        if (const auto err = write_pcm(std::span{SILENCE_BUF.data(), chunk}, nullptr, timeout_ms);
            err != ESP_OK) {
            return err;
        }
        remaining -= chunk;
    }
    return ESP_OK;
}

esp_err_t Speaker::play_tone(uint32_t frequency_hz, uint32_t duration_ms, uint32_t timeout_ms)
{
    if (!tx_handle_ || !enabled_) {
        return ESP_ERR_INVALID_STATE;
    }
    if (duration_ms == 0) {
        return ESP_OK;
    }
    if (frequency_hz == 0) {
        return play_silence(duration_ms, timeout_ms);
    }

    const size_t channels = channels_for_slot_mode(config_.slot_mode);
    const size_t total_frames = static_cast<size_t>(config_.sample_rate) * duration_ms / 1000U;
    if (total_frames == 0) {
        return ESP_OK;
    }

    const size_t fade_frames = std::min<size_t>(
        total_frames / 2U,
        static_cast<size_t>(config_.sample_rate) * static_cast<size_t>(TONE_FADE_MS) / 1000U);
    const float phase_step =
        TWO_PI * static_cast<float>(frequency_hz) / static_cast<float>(config_.sample_rate);

    std::array<int16_t, PCM_CHUNK_SAMPLES> buf{};
    const size_t max_frames_per_chunk = buf.size() / channels;
    float phase = 0.0f;

    for (size_t frame = 0; frame < total_frames;) {
        const size_t frames_this_chunk = std::min(max_frames_per_chunk, total_frames - frame);
        for (size_t i = 0; i < frames_this_chunk; ++i) {
            const size_t idx = frame + i;
            float env = 1.0f;
            if (fade_frames > 0) {
                if (idx < fade_frames) {
                    env = static_cast<float>(idx) / static_cast<float>(fade_frames);
                } else if (idx + fade_frames >= total_frames) {
                    env = static_cast<float>(total_frames - 1U - idx) /
                          static_cast<float>(fade_frames);
                }
            }

            const int16_t sample =
                static_cast<int16_t>(std::sin(phase) * TONE_PEAK_AMPLITUDE * env);
            phase += phase_step;
            if (phase >= TWO_PI) {
                phase -= TWO_PI;
            }

            if (channels == 2U) {
                buf[i * 2U] = sample;
                buf[i * 2U + 1U] = sample;
            } else {
                buf[i] = sample;
            }
        }

        if (const auto err = write_pcm(
                std::span{buf.data(), frames_this_chunk * channels}, nullptr, timeout_ms);
            err != ESP_OK) {
            return err;
        }
        frame += frames_this_chunk;
    }

    return ESP_OK;
}

esp_err_t Speaker::set_sd_level(bool enabled) noexcept
{
    if (!sd_configured_) {
        return ESP_OK;
    }
    return gpio_set_level(config_.sd_gpio, enabled ? 1 : 0);
}

} // namespace MAX98357A
