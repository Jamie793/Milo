#include "bsp_speaker.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <utility>

#include "hal_gpio.hpp"
#include "hal_i2s.hpp"
#include "hal_log.hpp"

namespace BSP {

namespace {

constexpr const char *TAG = "BSP_SPEAKER";
constexpr size_t PCM_CHUNK_SAMPLES = 256;
constexpr int32_t VOLUME_SCALE_SHIFT = 15;
constexpr int32_t VOLUME_SCALE_ONE = 1 << VOLUME_SCALE_SHIFT;
constexpr float TWO_PI = 6.28318530717958647692f;
constexpr float TONE_PEAK_AMPLITUDE = 10000.0f;
constexpr uint32_t TONE_FADE_MS = 10;
constexpr std::array<int16_t, PCM_CHUNK_SAMPLES> SILENCE_BUF{};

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

[[nodiscard]] constexpr int32_t volume_to_gain_q15(uint8_t volume) noexcept
{
    if (volume == 0) {
        return 0;
    }
    if (volume >= SPEAKER_MAX_VOLUME) {
        return VOLUME_SCALE_ONE;
    }
    // 平方律映射，更贴近人耳对数听感，同时避免浮点开销
    const uint32_t v = static_cast<uint32_t>(volume);
    return static_cast<int32_t>((v * v * static_cast<uint32_t>(VOLUME_SCALE_ONE)) /
                                (static_cast<uint32_t>(SPEAKER_MAX_VOLUME) * SPEAKER_MAX_VOLUME));
}

[[nodiscard]] constexpr size_t channel_count(AudioChannels channels) noexcept
{
    return (channels == AudioChannels::Stereo) ? 2U : 1U;
}

[[nodiscard]] constexpr HAL::I2sSlotMode to_hal_slot_mode(AudioChannels channels) noexcept
{
    return (channels == AudioChannels::Stereo) ? HAL::I2sSlotMode::StereoBoth
                                               : HAL::I2sSlotMode::MonoLeft;
}

} // namespace

struct Speaker::Impl {
    SpeakerConfig config{};
    HAL::I2sTxChannel i2s_tx;
    HAL::GpioOutput sd_pin;
    std::atomic<bool> muted{false};
    std::atomic<uint8_t> volume{SPEAKER_DEFAULT_VOLUME};
    float software_gain = SPEAKER_DEFAULT_GAIN;

    ~Impl()
    {
        (void)set_amp_enabled(false);
    }

    [[nodiscard]] Status set_amp_enabled(bool enabled) noexcept
    {
        if (!sd_pin.is_initialized()) {
            return Status::Ok;
        }
        return from_hal_status(sd_pin.set_level(enabled));
    }
};

Speaker::Speaker()
    : impl_(std::make_unique<Impl>())
{
}

Speaker::~Speaker()
{
    deinit();
}

Speaker::Speaker(Speaker &&other) noexcept = default;
Speaker &Speaker::operator=(Speaker &&other) noexcept = default;

Status Speaker::init(const SpeakerConfig &config)
{
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    if (config.sample_rate == 0 || config.bclk_pin < 0 ||
        config.ws_pin < 0 || config.dout_pin < 0) {
        HAL::log_printf(HAL::LogLevel::Error, TAG, "Invalid speaker configuration");
        return Status::InvalidArg;
    }

    deinit();

    impl_->config = config;
    impl_->volume.store(std::min(config.volume, SPEAKER_MAX_VOLUME), std::memory_order_release);
    impl_->software_gain = std::clamp(config.software_gain, 0.1f, SPEAKER_MAX_GAIN);
    impl_->muted.store(false, std::memory_order_release);

    if (config.sd_pin != PIN_NONE) {
        // I2S 时钟稳定前先关断功放，避免上电爆音
        if (const auto status = impl_->sd_pin.init(config.sd_pin, false); !HAL::is_ok(status)) {
            return from_hal_status(status);
        }
    }

    const HAL::I2sTxConfig tx_cfg{
        .port = config.i2s_port,
        .bclk_pin = config.bclk_pin,
        .ws_pin = config.ws_pin,
        .dout_pin = config.dout_pin,
        .sample_rate = config.sample_rate,
        .data_width = HAL::I2sDataWidth::Bits16,
        .slot_mode = to_hal_slot_mode(config.channels),
        .dma_desc_num = config.dma_desc_num,
        .dma_frame_num = config.dma_frame_num,
    };

    if (const auto status = impl_->i2s_tx.init(tx_cfg); !HAL::is_ok(status)) {
        deinit();
        return from_hal_status(status);
    }

    if (const auto status = impl_->set_amp_enabled(true); !is_ok(status)) {
        deinit();
        return status;
    }

    HAL::log_printf(HAL::LogLevel::Info, TAG,
                    "Initialized MAX98357A on I2S%d (BCLK=IO%d, LRC=IO%d, DIN=IO%d, SD=%d, %luHz, %s, vol=%u%%, gain=%.2fx)",
                    impl_->config.i2s_port,
                    impl_->config.bclk_pin,
                    impl_->config.ws_pin,
                    impl_->config.dout_pin,
                    impl_->config.sd_pin,
                    static_cast<unsigned long>(impl_->config.sample_rate),
                    (impl_->config.channels == AudioChannels::Stereo) ? "stereo" : "mono",
                    static_cast<unsigned>(impl_->volume.load(std::memory_order_acquire)),
                    static_cast<double>(impl_->software_gain));
    return Status::Ok;
}

void Speaker::deinit() noexcept
{
    if (!impl_) {
        return;
    }
    (void)impl_->set_amp_enabled(false);
    impl_->i2s_tx.deinit();
    impl_->sd_pin.deinit();
    impl_->muted.store(false, std::memory_order_release);
}

bool Speaker::is_initialized() const noexcept
{
    return impl_ && impl_->i2s_tx.is_initialized();
}

uint32_t Speaker::sample_rate() const noexcept
{
    return impl_ ? impl_->config.sample_rate : 0;
}

AudioChannels Speaker::channels() const noexcept
{
    return impl_ ? impl_->config.channels : AudioChannels::Mono;
}

Status Speaker::set_sample_rate(uint32_t sample_rate, AudioChannels channels)
{
    if (!impl_ || !impl_->i2s_tx.is_initialized()) {
        return Status::InvalidState;
    }
    if (const auto status = impl_->i2s_tx.reconfig(sample_rate, to_hal_slot_mode(channels));
        !HAL::is_ok(status)) {
        return from_hal_status(status);
    }
    impl_->config.sample_rate = sample_rate;
    impl_->config.channels = channels;
    return Status::Ok;
}

void Speaker::set_volume(uint8_t volume) noexcept
{
    if (impl_) {
        impl_->volume.store(std::min(volume, SPEAKER_MAX_VOLUME), std::memory_order_release);
    }
}

uint8_t Speaker::volume() const noexcept
{
    return impl_ ? impl_->volume.load(std::memory_order_acquire) : SPEAKER_DEFAULT_VOLUME;
}

Status Speaker::set_mute(bool mute)
{
    if (!impl_ || !impl_->i2s_tx.is_initialized()) {
        return Status::InvalidState;
    }
    impl_->muted.store(mute, std::memory_order_release);
    return impl_->set_amp_enabled(!mute);
}

bool Speaker::is_muted() const noexcept
{
    return impl_ && impl_->muted.load(std::memory_order_acquire);
}

Status Speaker::write_pcm(std::span<const int16_t> samples,
                          size_t *bytes_written,
                          uint32_t timeout_ms)
{
    if (bytes_written) {
        *bytes_written = 0;
    }
    if (!impl_ || !impl_->i2s_tx.is_initialized()) {
        return Status::InvalidState;
    }
    if (samples.empty()) {
        return Status::Ok;
    }

    const int32_t base_gain_q15 =
        impl_->muted.load(std::memory_order_acquire)
            ? 0
            : volume_to_gain_q15(impl_->volume.load(std::memory_order_acquire));
    const int32_t gain_q15 = static_cast<int32_t>(
        std::lround(static_cast<float>(base_gain_q15) * impl_->software_gain));

    if (gain_q15 == VOLUME_SCALE_ONE) {
        const std::span<const uint8_t> raw_bytes{
            reinterpret_cast<const uint8_t *>(samples.data()),
            samples.size_bytes(),
        };
        return from_hal_status(impl_->i2s_tx.write(raw_bytes, bytes_written, timeout_ms));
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
        const std::span<const uint8_t> chunk_bytes{
            reinterpret_cast<const uint8_t *>(scaled_buf.data()),
            chunk * sizeof(int16_t),
        };
        const auto status = impl_->i2s_tx.write(chunk_bytes, &written, timeout_ms);
        total_written += written;
        if (!HAL::is_ok(status)) {
            if (bytes_written) {
                *bytes_written = total_written;
            }
            return from_hal_status(status);
        }
        offset += chunk;
    }

    if (bytes_written) {
        *bytes_written = total_written;
    }
    return Status::Ok;
}

Status Speaker::play_silence(uint32_t duration_ms, uint32_t timeout_ms)
{
    if (!impl_ || !impl_->i2s_tx.is_initialized()) {
        return Status::InvalidState;
    }
    if (duration_ms == 0) {
        return Status::Ok;
    }

    const size_t ch = channel_count(impl_->config.channels);
    const size_t total_samples =
        (static_cast<size_t>(impl_->config.sample_rate) * duration_ms / 1000U) * ch;

    size_t remaining = total_samples;
    while (remaining > 0) {
        const size_t chunk = std::min(remaining, SILENCE_BUF.size());
        if (const auto status = write_pcm(std::span{SILENCE_BUF.data(), chunk}, nullptr, timeout_ms);
            !is_ok(status)) {
            return status;
        }
        remaining -= chunk;
    }
    return Status::Ok;
}

Status Speaker::play_tone(uint32_t frequency_hz, uint32_t duration_ms, uint32_t timeout_ms)
{
    if (!impl_ || !impl_->i2s_tx.is_initialized()) {
        return Status::InvalidState;
    }
    if (duration_ms == 0) {
        return Status::Ok;
    }
    if (frequency_hz == 0) {
        return play_silence(duration_ms, timeout_ms);
    }

    const size_t ch = channel_count(impl_->config.channels);
    const size_t total_frames = static_cast<size_t>(impl_->config.sample_rate) * duration_ms / 1000U;
    if (total_frames == 0) {
        return Status::Ok;
    }

    const size_t fade_frames = std::min<size_t>(
        total_frames / 2U,
        static_cast<size_t>(impl_->config.sample_rate) * static_cast<size_t>(TONE_FADE_MS) / 1000U);
    const float phase_step =
        TWO_PI * static_cast<float>(frequency_hz) / static_cast<float>(impl_->config.sample_rate);

    std::array<int16_t, PCM_CHUNK_SAMPLES> buf{};
    const size_t max_frames_per_chunk = buf.size() / ch;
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

            if (ch == 2U) {
                buf[i * 2U] = sample;
                buf[i * 2U + 1U] = sample;
            } else {
                buf[i] = sample;
            }
        }

        if (const auto status =
                write_pcm(std::span{buf.data(), frames_this_chunk * ch}, nullptr, timeout_ms);
            !is_ok(status)) {
            return status;
        }
        frame += frames_this_chunk;
    }

    return Status::Ok;
}

} // namespace BSP
