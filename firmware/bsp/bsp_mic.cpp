#include "bsp_mic.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <utility>

#include "hal_i2s.hpp"
#include "hal_log.hpp"

namespace BSP {

namespace {

constexpr const char *TAG = "BSP_MIC";
constexpr size_t PCM_CHUNK_FRAMES = 256;

[[nodiscard]] constexpr Status from_hal_status(HAL::Status status) noexcept
{
    switch (status) {
    case HAL::Status::Ok:
        return Status::Ok;
    case HAL::Status::InvalidArg:
        return Status::InvalidArg;
    case HAL::Status::InvalidState:
        return Status::InvalidState;
    case HAL::Status::NoMem:
        return Status::NoMem;
    case HAL::Status::Timeout:
        return Status::Timeout;
    case HAL::Status::IoError:
        return Status::IoError;
    case HAL::Status::Failed:
    default:
        return Status::Failed;
    }
}

[[nodiscard]] constexpr bool uses_stereo_slots(MicChannelMode mode) noexcept
{
    return mode == MicChannelMode::Auto;
}

[[nodiscard]] constexpr const char *channel_mode_name(MicChannelMode mode) noexcept
{
    switch (mode) {
    case MicChannelMode::Left:
        return "left";
    case MicChannelMode::Right:
        return "right";
    case MicChannelMode::Auto:
    default:
        return "auto";
    }
}

[[nodiscard]] constexpr HAL::I2sSlotMode to_hal_slot_mode(MicChannelMode mode) noexcept
{
    switch (mode) {
    case MicChannelMode::Left:
        return HAL::I2sSlotMode::MonoLeft;
    case MicChannelMode::Right:
        return HAL::I2sSlotMode::MonoRight;
    case MicChannelMode::Auto:
    default:
        return HAL::I2sSlotMode::StereoBoth;
    }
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

struct Microphone::Impl {
    MicConfig config{};
    HAL::I2sRxChannel i2s_rx;
    std::atomic<uint8_t> bit_shift{MIC_DEFAULT_BIT_SHIFT};
    std::array<int32_t, PCM_CHUNK_FRAMES * 2U> raw_buf{};
};

Microphone::Microphone()
    : impl_(std::make_unique<Impl>())
{
}

Microphone::~Microphone()
{
    deinit();
}

Microphone::Microphone(Microphone &&other) noexcept = default;
Microphone &Microphone::operator=(Microphone &&other) noexcept = default;

Status Microphone::init(const MicConfig &config)
{
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    if (config.sample_rate == 0 || config.bclk_pin < 0 ||
        config.ws_pin < 0 || config.din_pin < 0) {
        HAL::log_printf(HAL::LogLevel::Error, TAG, "Invalid microphone configuration");
        return Status::InvalidArg;
    }

    deinit();

    impl_->config = config;
    impl_->bit_shift.store(std::min(config.bit_shift, MIC_MAX_BIT_SHIFT),
                           std::memory_order_release);

    const HAL::I2sRxConfig rx_cfg{
        .port = config.i2s_port,
        .bclk_pin = config.bclk_pin,
        .ws_pin = config.ws_pin,
        .din_pin = config.din_pin,
        .sample_rate = config.sample_rate,
        .data_width = HAL::I2sDataWidth::Bits32,
        .slot_mode = to_hal_slot_mode(config.channel_mode),
        .dma_desc_num = config.dma_desc_num,
        .dma_frame_num = config.dma_frame_num,
    };

    if (const auto status = impl_->i2s_rx.init(rx_cfg); !HAL::is_ok(status)) {
        return from_hal_status(status);
    }

    if (impl_->config.warmup_ms > 0) {
        if (const auto status = discard(impl_->config.warmup_ms); !is_ok(status)) {
            HAL::log_printf(HAL::LogLevel::Error, TAG, "Warmup discard failed: %s",
                            status_name(status));
            deinit();
            return status;
        }
    }

    HAL::log_printf(HAL::LogLevel::Info, TAG,
                    "Initialized INMP441 on I2S%d (SCK=IO%d, WS=IO%d, SD=IO%d, %luHz, mode=%s, shift=%u)",
                    impl_->config.i2s_port,
                    impl_->config.bclk_pin,
                    impl_->config.ws_pin,
                    impl_->config.din_pin,
                    static_cast<unsigned long>(impl_->config.sample_rate),
                    channel_mode_name(impl_->config.channel_mode),
                    static_cast<unsigned>(impl_->bit_shift.load(std::memory_order_acquire)));
    return Status::Ok;
}

void Microphone::deinit() noexcept
{
    if (impl_) {
        impl_->i2s_rx.deinit();
    }
}

bool Microphone::is_initialized() const noexcept
{
    return impl_ && impl_->i2s_rx.is_initialized();
}

uint32_t Microphone::sample_rate() const noexcept
{
    return impl_ ? impl_->config.sample_rate : 0;
}

MicChannelMode Microphone::channel_mode() const noexcept
{
    return impl_ ? impl_->config.channel_mode : MicChannelMode::Auto;
}

Status Microphone::set_sample_rate(uint32_t sample_rate)
{
    if (!impl_ || !impl_->i2s_rx.is_initialized()) {
        return Status::InvalidState;
    }
    if (const auto status = impl_->i2s_rx.reconfig_clock(sample_rate); !HAL::is_ok(status)) {
        return from_hal_status(status);
    }
    impl_->config.sample_rate = sample_rate;
    return Status::Ok;
}

void Microphone::set_bit_shift(uint8_t bit_shift) noexcept
{
    if (impl_) {
        impl_->bit_shift.store(std::min(bit_shift, MIC_MAX_BIT_SHIFT), std::memory_order_release);
    }
}

uint8_t Microphone::bit_shift() const noexcept
{
    return impl_ ? impl_->bit_shift.load(std::memory_order_acquire) : MIC_DEFAULT_BIT_SHIFT;
}

Status Microphone::discard(uint32_t duration_ms, uint32_t timeout_ms)
{
    if (!impl_ || !impl_->i2s_rx.is_initialized()) {
        return Status::InvalidState;
    }
    if (duration_ms == 0) {
        return Status::Ok;
    }

    const size_t slots_per_frame = uses_stereo_slots(impl_->config.channel_mode) ? 2U : 1U;
    const size_t bytes_per_frame = sizeof(int32_t) * slots_per_frame;
    const size_t total_frames =
        static_cast<size_t>(static_cast<uint64_t>(impl_->config.sample_rate) * duration_ms / 1000U);
    if (total_frames == 0) {
        return Status::Ok;
    }

    auto &raw_buf = impl_->raw_buf;
    size_t remaining_frames = total_frames;

    while (remaining_frames > 0) {
        const size_t chunk_frames = std::min(remaining_frames, PCM_CHUNK_FRAMES);
        size_t bytes_read = 0;
        const std::span<uint8_t> raw_bytes{
            reinterpret_cast<uint8_t *>(raw_buf.data()),
            chunk_frames * bytes_per_frame,
        };
        if (const auto status = impl_->i2s_rx.read(raw_bytes, &bytes_read, timeout_ms);
            !HAL::is_ok(status)) {
            return from_hal_status(status);
        }
        const size_t frames = bytes_read / bytes_per_frame;
        if (frames == 0) {
            continue;
        }
        remaining_frames -= std::min(remaining_frames, frames);
    }

    return Status::Ok;
}

Status Microphone::read_pcm(std::span<int16_t> out_samples,
                            size_t *samples_read,
                            uint32_t timeout_ms,
                            MicCaptureStats *stats)
{
    if (samples_read) {
        *samples_read = 0;
    }
    if (stats) {
        *stats = MicCaptureStats{};
    }
    if (!impl_ || !impl_->i2s_rx.is_initialized()) {
        return Status::InvalidState;
    }
    if (out_samples.empty()) {
        return Status::Ok;
    }

    const bool stereo_slots = uses_stereo_slots(impl_->config.channel_mode);
    const size_t slots_per_frame = stereo_slots ? 2U : 1U;
    const size_t bytes_per_frame = sizeof(int32_t) * slots_per_frame;

    auto &raw_buf = impl_->raw_buf;
    const uint8_t bit_shift = impl_->bit_shift.load(std::memory_order_acquire);
    size_t offset = 0;

    int32_t raw_min = std::numeric_limits<int32_t>::max();
    int32_t raw_max = std::numeric_limits<int32_t>::min();
    int32_t pcm_peak = 0;
    uint64_t pcm_abs_sum = 0;
    size_t left_non_zero = 0;
    size_t right_non_zero = 0;

    HAL::Status read_status = HAL::Status::Ok;
    while (offset < out_samples.size()) {
        const size_t frames_to_read = std::min(PCM_CHUNK_FRAMES, out_samples.size() - offset);
        size_t bytes_read = 0;
        const std::span<uint8_t> raw_bytes{
            reinterpret_cast<uint8_t *>(raw_buf.data()),
            frames_to_read * bytes_per_frame,
        };
        read_status = impl_->i2s_rx.read(raw_bytes, &bytes_read, timeout_ms);
        if (!HAL::is_ok(read_status)) {
            HAL::log_printf(HAL::LogLevel::Error, TAG, "HAL I2S RX read failed: %s",
                            HAL::status_name(read_status));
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
                    if (impl_->config.channel_mode == MicChannelMode::Left) {
                        ++left_non_zero;
                    } else {
                        ++right_non_zero;
                    }
                }
            }

            const int16_t pcm = raw_to_pcm16(raw, bit_shift);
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

    return from_hal_status(read_status);
}

Status Microphone::record_pcm(uint32_t duration_ms,
                              std::vector<int16_t> &out_pcm,
                              MicCaptureStats *stats,
                              uint32_t timeout_ms)
{
    out_pcm.clear();
    if (stats) {
        *stats = MicCaptureStats{};
    }
    if (!impl_ || !impl_->i2s_rx.is_initialized()) {
        return Status::InvalidState;
    }
    if (duration_ms == 0) {
        return Status::Ok;
    }

    const size_t total_samples =
        static_cast<size_t>(static_cast<uint64_t>(impl_->config.sample_rate) * duration_ms / 1000U);
    if (total_samples == 0) {
        return Status::Ok;
    }

    out_pcm.resize(total_samples);
    size_t samples_read = 0;
    const Status status = read_pcm(out_pcm, &samples_read, timeout_ms, stats);
    out_pcm.resize(samples_read);
    return status;
}

} // namespace BSP
