#include "inmp441.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"

namespace INMP441 {

namespace {

constexpr const char *TAG = "INMP441";
constexpr size_t PCM_CHUNK_FRAMES = 256;

[[nodiscard]] constexpr bool uses_stereo_slots(ChannelMode mode) noexcept
{
    return mode == ChannelMode::Auto;
}

[[nodiscard]] constexpr const char *channel_mode_name(ChannelMode mode) noexcept
{
    switch (mode) {
    case ChannelMode::Left:
        return "left";
    case ChannelMode::Right:
        return "right";
    case ChannelMode::Auto:
    default:
        return "auto";
    }
}

[[nodiscard]] i2s_std_slot_config_t make_slot_config(ChannelMode mode) noexcept
{
    const i2s_slot_mode_t slot_mode =
        uses_stereo_slots(mode) ? I2S_SLOT_MODE_STEREO : I2S_SLOT_MODE_MONO;
    i2s_std_slot_config_t slot_cfg =
        I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, slot_mode);

    switch (mode) {
    case ChannelMode::Left:
        slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
        break;
    case ChannelMode::Right:
        slot_cfg.slot_mask = I2S_STD_SLOT_RIGHT;
        break;
    case ChannelMode::Auto:
    default:
        slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
        break;
    }
    return slot_cfg;
}

[[nodiscard]] constexpr int16_t raw_to_pcm16(int32_t raw, uint8_t bit_shift) noexcept
{
    // INMP441 为 32 位槽内 24 位左对齐数据，右移并限幅到 int16_t
    const int32_t scaled = std::clamp<int32_t>(
        raw >> bit_shift,
        std::numeric_limits<int16_t>::min(),
        std::numeric_limits<int16_t>::max());
    return static_cast<int16_t>(scaled);
}

} // namespace

Microphone::~Microphone()
{
    deinit();
}

Microphone::Microphone(Microphone &&other) noexcept
    : config_(other.config_)
    , rx_handle_(std::exchange(other.rx_handle_, nullptr))
    , enabled_(std::exchange(other.enabled_, false))
    , bit_shift_(other.bit_shift_)
{
}

Microphone &Microphone::operator=(Microphone &&other) noexcept
{
    if (this != &other) {
        deinit();
        config_ = other.config_;
        rx_handle_ = std::exchange(other.rx_handle_, nullptr);
        enabled_ = std::exchange(other.enabled_, false);
        bit_shift_ = other.bit_shift_;
    }
    return *this;
}

esp_err_t Microphone::init(const Config &config)
{
    if (config.sample_rate == 0 || config.bclk_gpio == GPIO_NUM_NC ||
        config.ws_gpio == GPIO_NUM_NC || config.din_gpio == GPIO_NUM_NC) {
        ESP_LOGE(TAG, "Invalid INMP441 configuration");
        return ESP_ERR_INVALID_ARG;
    }

    deinit();

    config_ = config;
    bit_shift_ = std::min(config.bit_shift, MAX_BIT_SHIFT);

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(config_.i2s_port, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = config_.dma_desc_num;
    chan_cfg.dma_frame_num = config_.dma_frame_num;
    chan_cfg.auto_clear = true;

    if (const auto err = i2s_new_channel(&chan_cfg, nullptr, &rx_handle_); err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        deinit();
        return err;
    }

    i2s_std_config_t std_cfg{};
    std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(config_.sample_rate);
    std_cfg.slot_cfg = make_slot_config(config_.channel_mode);
    std_cfg.gpio_cfg = {
        .mclk = I2S_GPIO_UNUSED,
        .bclk = config_.bclk_gpio,
        .ws = config_.ws_gpio,
        .dout = I2S_GPIO_UNUSED,
        .din = config_.din_gpio,
        .invert_flags = {
            .mclk_inv = false,
            .bclk_inv = false,
            .ws_inv = false,
        },
    };

    if (const auto err = i2s_channel_init_std_mode(rx_handle_, &std_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_init_std_mode failed: %s", esp_err_to_name(err));
        deinit();
        return err;
    }

    if (const auto err = i2s_channel_enable(rx_handle_); err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_enable failed: %s", esp_err_to_name(err));
        deinit();
        return err;
    }
    enabled_ = true;

    if (config_.warmup_ms > 0) {
        if (const auto err = discard(config_.warmup_ms); err != ESP_OK) {
            ESP_LOGE(TAG, "Warmup discard failed: %s", esp_err_to_name(err));
            deinit();
            return err;
        }
    }

    ESP_LOGI(TAG,
             "Initialized INMP441 on I2S%d (SCK=IO%d, WS=IO%d, SD=IO%d, %luHz, mode=%s, shift=%u)",
             static_cast<int>(config_.i2s_port),
             static_cast<int>(config_.bclk_gpio),
             static_cast<int>(config_.ws_gpio),
             static_cast<int>(config_.din_gpio),
             static_cast<unsigned long>(config_.sample_rate),
             channel_mode_name(config_.channel_mode),
             static_cast<unsigned>(bit_shift_));
    return ESP_OK;
}

void Microphone::deinit() noexcept
{
    if (rx_handle_) {
        if (enabled_) {
            i2s_channel_disable(rx_handle_);
            enabled_ = false;
        }
        i2s_del_channel(rx_handle_);
        rx_handle_ = nullptr;
    }
}

esp_err_t Microphone::set_sample_rate(uint32_t sample_rate)
{
    if (!rx_handle_) {
        return ESP_ERR_INVALID_STATE;
    }
    if (sample_rate == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (sample_rate == config_.sample_rate) {
        return ESP_OK;
    }

    if (enabled_) {
        if (const auto err = i2s_channel_disable(rx_handle_); err != ESP_OK) {
            return err;
        }
        enabled_ = false;
    }

    const i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    if (const auto err = i2s_channel_reconfig_std_clock(rx_handle_, &clk_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to reconfigure I2S clock to %luHz: %s",
                 static_cast<unsigned long>(sample_rate), esp_err_to_name(err));
        return err;
    }
    if (const auto err = i2s_channel_enable(rx_handle_); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to re-enable I2S channel: %s", esp_err_to_name(err));
        return err;
    }

    enabled_ = true;
    config_.sample_rate = sample_rate;
    return ESP_OK;
}

void Microphone::set_bit_shift(uint8_t bit_shift) noexcept
{
    bit_shift_ = std::min(bit_shift, MAX_BIT_SHIFT);
}

esp_err_t Microphone::discard(uint32_t duration_ms, uint32_t timeout_ms)
{
    if (!rx_handle_ || !enabled_) {
        return ESP_ERR_INVALID_STATE;
    }
    if (duration_ms == 0) {
        return ESP_OK;
    }

    const size_t slots_per_frame = uses_stereo_slots(config_.channel_mode) ? 2U : 1U;
    const size_t bytes_per_frame = sizeof(int32_t) * slots_per_frame;
    const size_t total_frames =
        static_cast<size_t>(static_cast<uint64_t>(config_.sample_rate) * duration_ms / 1000U);
    if (total_frames == 0) {
        return ESP_OK;
    }

    std::array<int32_t, PCM_CHUNK_FRAMES * 2U> raw_buf{};
    const TickType_t timeout_ticks = pdMS_TO_TICKS(timeout_ms);
    size_t remaining_frames = total_frames;

    while (remaining_frames > 0) {
        const size_t chunk_frames = std::min(remaining_frames, PCM_CHUNK_FRAMES);
        size_t bytes_read = 0;
        if (const auto err = i2s_channel_read(rx_handle_,
                                              raw_buf.data(),
                                              chunk_frames * bytes_per_frame,
                                              &bytes_read,
                                              timeout_ticks);
            err != ESP_OK) {
            return err;
        }
        const size_t frames = bytes_read / bytes_per_frame;
        if (frames == 0) {
            continue;
        }
        remaining_frames -= std::min(remaining_frames, frames);
    }

    return ESP_OK;
}

esp_err_t Microphone::read_pcm(std::span<int16_t> out_samples,
                               size_t *samples_read,
                               uint32_t timeout_ms,
                               CaptureStats *stats)
{
    if (samples_read) {
        *samples_read = 0;
    }
    if (stats) {
        *stats = CaptureStats{};
    }
    if (!rx_handle_ || !enabled_) {
        return ESP_ERR_INVALID_STATE;
    }
    if (out_samples.empty()) {
        return ESP_OK;
    }

    const bool stereo_slots = uses_stereo_slots(config_.channel_mode);
    const size_t slots_per_frame = stereo_slots ? 2U : 1U;
    const size_t bytes_per_frame = sizeof(int32_t) * slots_per_frame;
    const TickType_t timeout_ticks = pdMS_TO_TICKS(timeout_ms);

    std::array<int32_t, PCM_CHUNK_FRAMES * 2U> raw_buf{};
    size_t offset = 0;

    int32_t raw_min = std::numeric_limits<int32_t>::max();
    int32_t raw_max = std::numeric_limits<int32_t>::min();
    int32_t pcm_peak = 0;
    uint64_t pcm_abs_sum = 0;
    size_t left_non_zero = 0;
    size_t right_non_zero = 0;

    esp_err_t read_err = ESP_OK;
    while (offset < out_samples.size()) {
        const size_t frames_to_read = std::min(PCM_CHUNK_FRAMES, out_samples.size() - offset);
        size_t bytes_read = 0;
        read_err = i2s_channel_read(rx_handle_,
                                    raw_buf.data(),
                                    frames_to_read * bytes_per_frame,
                                    &bytes_read,
                                    timeout_ticks);
        if (read_err != ESP_OK) {
            ESP_LOGE(TAG, "i2s_channel_read failed: %s", esp_err_to_name(read_err));
            break;
        }

        const size_t frames = std::min(bytes_read / bytes_per_frame, out_samples.size() - offset);
        for (size_t i = 0; i < frames; ++i) {
            int32_t raw = 0;
            if (stereo_slots) {
                const int32_t left = raw_buf[i * 2U];
                const int32_t right = raw_buf[i * 2U + 1U];
                if (left != 0) {
                    ++left_non_zero;
                }
                if (right != 0) {
                    ++right_non_zero;
                }
                raw = (left != 0) ? left : right;
            } else {
                raw = raw_buf[i];
                if (raw != 0) {
                    if (config_.channel_mode == ChannelMode::Left) {
                        ++left_non_zero;
                    } else {
                        ++right_non_zero;
                    }
                }
            }

            const int16_t pcm = raw_to_pcm16(raw, bit_shift_);
            out_samples[offset++] = pcm;

            if (stats) {
                raw_min = std::min(raw_min, raw);
                raw_max = std::max(raw_max, raw);
                const int32_t abs_val = (pcm < 0) ? -static_cast<int32_t>(pcm)
                                                  : static_cast<int32_t>(pcm);
                pcm_peak = std::max(pcm_peak, abs_val);
                pcm_abs_sum += static_cast<uint64_t>(abs_val);
            }
        }
    }

    if (samples_read) {
        *samples_read = offset;
    }
    if (stats && offset > 0) {
        stats->samples = offset;
        stats->left_non_zero = left_non_zero;
        stats->right_non_zero = right_non_zero;
        stats->raw_min = raw_min;
        stats->raw_max = raw_max;
        stats->pcm_peak = static_cast<int16_t>(
            std::min<int32_t>(pcm_peak, std::numeric_limits<int16_t>::max()));
        stats->pcm_avg_abs = static_cast<uint32_t>(pcm_abs_sum / offset);
    }

    return read_err;
}

esp_err_t Microphone::record_pcm(uint32_t duration_ms,
                                 std::vector<int16_t> &out_pcm,
                                 CaptureStats *stats,
                                 uint32_t timeout_ms)
{
    out_pcm.clear();
    if (stats) {
        *stats = CaptureStats{};
    }
    if (!rx_handle_ || !enabled_) {
        return ESP_ERR_INVALID_STATE;
    }
    if (duration_ms == 0) {
        return ESP_OK;
    }

    const size_t total_samples =
        static_cast<size_t>(static_cast<uint64_t>(config_.sample_rate) * duration_ms / 1000U);
    if (total_samples == 0) {
        return ESP_OK;
    }

    out_pcm.resize(total_samples);
    size_t samples_read = 0;
    const esp_err_t err = read_pcm(out_pcm, &samples_read, timeout_ms, stats);
    out_pcm.resize(samples_read);
    return err;
}

} // namespace INMP441
