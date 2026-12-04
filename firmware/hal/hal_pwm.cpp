#include "hal_pwm.hpp"

#include <algorithm>

#include "driver/ledc.h"
#include "esp_err.h"

namespace HAL {

namespace {

constexpr ledc_mode_t PWM_MODE = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_bit_t PWM_DUTY_RES = LEDC_TIMER_10_BIT;
constexpr uint32_t PWM_MAX_DUTY = (1U << 10U) - 1U;

[[nodiscard]] Status from_esp_err(esp_err_t err) noexcept
{
    switch (err) {
    case ESP_OK:
        return Status::Ok;
    case ESP_ERR_INVALID_ARG:
        return Status::InvalidArg;
    case ESP_ERR_INVALID_STATE:
        return Status::InvalidState;
    case ESP_ERR_NO_MEM:
        return Status::NoMem;
    default:
        return Status::Failed;
    }
}

} // namespace

struct PwmChannel::Impl {
    ledc_timer_t timer = LEDC_TIMER_0;
    ledc_channel_t channel = LEDC_CHANNEL_0;
    bool active_high = true;
    bool initialized = false;
};

PwmChannel::PwmChannel()
    : impl_(std::make_unique<Impl>())
{
}

PwmChannel::~PwmChannel()
{
    deinit();
}

PwmChannel::PwmChannel(PwmChannel &&other) noexcept = default;
PwmChannel &PwmChannel::operator=(PwmChannel &&other) noexcept = default;

Status PwmChannel::init(const PwmConfig &config)
{
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    deinit();

    if (config.pin < 0 || config.freq_hz == 0) {
        return Status::InvalidArg;
    }

    impl_->timer = static_cast<ledc_timer_t>(config.timer);
    impl_->channel = static_cast<ledc_channel_t>(config.channel);
    impl_->active_high = config.active_high;

    const ledc_timer_config_t timer_cfg{
        .speed_mode = PWM_MODE,
        .duty_resolution = PWM_DUTY_RES,
        .timer_num = impl_->timer,
        .freq_hz = config.freq_hz,
        .clk_cfg = LEDC_AUTO_CLK,
        .deconfigure = false,
    };
    if (const esp_err_t err = ledc_timer_config(&timer_cfg); err != ESP_OK) {
        return from_esp_err(err);
    }

    const uint8_t clamped = std::min<uint8_t>(config.initial_percent, 100);
    const uint32_t raw_duty = (static_cast<uint32_t>(clamped) * PWM_MAX_DUTY) / 100U;
    const uint32_t duty = impl_->active_high ? raw_duty : (PWM_MAX_DUTY - raw_duty);

    ledc_channel_config_t ch_cfg{};
    ch_cfg.gpio_num = config.pin;
    ch_cfg.speed_mode = PWM_MODE;
    ch_cfg.channel = impl_->channel;
    ch_cfg.timer_sel = impl_->timer;
    ch_cfg.duty = duty;
    ch_cfg.hpoint = 0;

    if (const esp_err_t err = ledc_channel_config(&ch_cfg); err != ESP_OK) {
        return from_esp_err(err);
    }

    impl_->initialized = true;
    return Status::Ok;
}

void PwmChannel::deinit() noexcept
{
    if (!impl_ || !impl_->initialized) {
        return;
    }
    (void)set_duty_percent(0);
    impl_->initialized = false;
}

bool PwmChannel::is_initialized() const noexcept
{
    return impl_ && impl_->initialized;
}

Status PwmChannel::set_duty_percent(uint8_t percent) noexcept
{
    if (!is_initialized()) {
        return Status::InvalidState;
    }
    const uint8_t clamped = std::min<uint8_t>(percent, 100);
    const uint32_t raw_duty = (static_cast<uint32_t>(clamped) * PWM_MAX_DUTY) / 100U;
    const uint32_t duty = impl_->active_high ? raw_duty : (PWM_MAX_DUTY - raw_duty);

    if (const esp_err_t err = ledc_set_duty(PWM_MODE, impl_->channel, duty); err != ESP_OK) {
        return from_esp_err(err);
    }
    return from_esp_err(ledc_update_duty(PWM_MODE, impl_->channel));
}

} // namespace HAL
