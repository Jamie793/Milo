#include "bsp_button.hpp"

#include <utility>

#include "hal_gpio.hpp"
#include "hal_log.hpp"

namespace BSP {

namespace {

constexpr const char *TAG = "BSP_BUTTON";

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

[[nodiscard]] constexpr HAL::GpioPull resolve_pull_mode(const ButtonConfig &cfg) noexcept
{
    if (!cfg.enable_internal_pull) {
        return HAL::GpioPull::Floating;
    }
    return cfg.active_low ? HAL::GpioPull::PullUp : HAL::GpioPull::PullDown;
}

} // namespace

struct Button::Impl {
    ButtonConfig config{};
    HAL::GpioInput gpio_in;
    bool sample_initialized = false;
    bool raw_pressed = false;
    bool stable_pressed = false;
    bool long_press_fired = false;
    uint32_t raw_changed_ms = 0;
    uint32_t press_start_ms = 0;

    void reset_state() noexcept
    {
        sample_initialized = false;
        raw_pressed = false;
        stable_pressed = false;
        long_press_fired = false;
        raw_changed_ms = 0;
        press_start_ms = 0;
    }
};

Button::Button()
    : impl_(std::make_unique<Impl>())
{
}

Button::~Button()
{
    deinit();
}

Button::Button(Button &&other) noexcept = default;
Button &Button::operator=(Button &&other) noexcept = default;

Status Button::init(const ButtonConfig &config)
{
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    if (config.pin < 0) {
        HAL::log_printf(HAL::LogLevel::Error, TAG, "Invalid button pin: %d", config.pin);
        return Status::InvalidArg;
    }

    deinit();

    const HAL::GpioPull pull = resolve_pull_mode(config);
    if (const auto status = impl_->gpio_in.init(config.pin, pull); !HAL::is_ok(status)) {
        return from_hal_status(status);
    }

    impl_->config = config;
    impl_->reset_state();

    HAL::log_printf(HAL::LogLevel::Info,
                    TAG,
                    "Initialized button on IO%d (active_%s, debounce=%lums, long_press=%lums)",
                    config.pin,
                    config.active_low ? "low" : "high",
                    static_cast<unsigned long>(config.debounce_ms),
                    static_cast<unsigned long>(config.long_press_ms));
    return Status::Ok;
}

void Button::deinit() noexcept
{
    if (!impl_) {
        return;
    }
    impl_->gpio_in.deinit();
    impl_->reset_state();
}

bool Button::is_initialized() const noexcept
{
    return impl_ && impl_->gpio_in.is_initialized();
}

PinId Button::pin() const noexcept
{
    return (impl_ && impl_->gpio_in.is_initialized()) ? impl_->config.pin : PIN_NONE;
}

bool Button::is_pressed() const noexcept
{
    if (!impl_ || !impl_->gpio_in.is_initialized()) {
        return false;
    }
    const auto level = impl_->gpio_in.read_level();
    if (!level) {
        return false;
    }
    return impl_->config.active_low ? !(*level) : *level;
}

bool Button::is_debounced_pressed() const noexcept
{
    return impl_ && impl_->gpio_in.is_initialized() && impl_->stable_pressed;
}

ButtonEvent Button::update(uint32_t now_ms) noexcept
{
    if (!impl_ || !impl_->gpio_in.is_initialized()) {
        return ButtonEvent::None;
    }

    const bool raw = is_pressed();
    if (!impl_->sample_initialized) {
        impl_->sample_initialized = true;
        impl_->raw_pressed = raw;
        impl_->stable_pressed = raw;
        impl_->raw_changed_ms = now_ms;
        impl_->press_start_ms = now_ms;
        impl_->long_press_fired = false;
        return ButtonEvent::None;
    }

    if (raw != impl_->raw_pressed) {
        impl_->raw_pressed = raw;
        impl_->raw_changed_ms = now_ms;
    }

    if (impl_->raw_pressed != impl_->stable_pressed &&
        (now_ms - impl_->raw_changed_ms) >= impl_->config.debounce_ms) {
        impl_->stable_pressed = impl_->raw_pressed;
        if (impl_->stable_pressed) {
            impl_->press_start_ms = now_ms;
            impl_->long_press_fired = false;
        } else if (!impl_->long_press_fired) {
            return ButtonEvent::ShortPress;
        }
    }

    if (impl_->stable_pressed && !impl_->long_press_fired && impl_->config.long_press_ms > 0 &&
        (now_ms - impl_->press_start_ms) >= impl_->config.long_press_ms) {
        impl_->long_press_fired = true;
        return ButtonEvent::LongPress;
    }

    return ButtonEvent::None;
}

void Button::reset() noexcept
{
    if (impl_) {
        impl_->reset_state();
    }
}

} // namespace BSP
