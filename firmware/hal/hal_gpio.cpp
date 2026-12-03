#include "hal_gpio.hpp"

#include <utility>

#include "driver/gpio.h"
#include "esp_log.h"

namespace HAL {

namespace {

constexpr const char *TAG = "HAL_GPIO";

[[nodiscard]] constexpr Status from_esp_err(esp_err_t err) noexcept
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
    case ESP_ERR_TIMEOUT:
        return Status::Timeout;
    default:
        return Status::Failed;
    }
}

} // namespace

GpioOutput::~GpioOutput()
{
    deinit();
}

GpioOutput::GpioOutput(GpioOutput &&other) noexcept
    : pin_(std::exchange(other.pin_, PIN_NONE))
    , configured_(std::exchange(other.configured_, false))
{
}

GpioOutput &GpioOutput::operator=(GpioOutput &&other) noexcept
{
    if (this != &other) {
        deinit();
        pin_ = std::exchange(other.pin_, PIN_NONE);
        configured_ = std::exchange(other.configured_, false);
    }
    return *this;
}

Status GpioOutput::init(PinId pin, bool initial_level)
{
    if (pin < 0 || pin >= static_cast<PinId>(GPIO_NUM_MAX)) {
        return Status::InvalidArg;
    }

    deinit();

    const gpio_config_t io_cfg{
        .pin_bit_mask = 1ULL << static_cast<uint32_t>(pin),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (const auto err = gpio_config(&io_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config(%d) failed: %s", pin, esp_err_to_name(err));
        return from_esp_err(err);
    }

    pin_ = pin;
    configured_ = true;

    if (const auto status = set_level(initial_level); !is_ok(status)) {
        deinit();
        return status;
    }
    return Status::Ok;
}

void GpioOutput::deinit() noexcept
{
    if (configured_) {
        gpio_reset_pin(static_cast<gpio_num_t>(pin_));
        pin_ = PIN_NONE;
        configured_ = false;
    }
}

Status GpioOutput::set_level(bool high) noexcept
{
    if (!configured_) {
        return Status::InvalidState;
    }
    return from_esp_err(gpio_set_level(static_cast<gpio_num_t>(pin_), high ? 1 : 0));
}

GpioInput::~GpioInput()
{
    deinit();
}

GpioInput::GpioInput(GpioInput &&other) noexcept
    : pin_(std::exchange(other.pin_, PIN_NONE))
    , configured_(std::exchange(other.configured_, false))
{
}

GpioInput &GpioInput::operator=(GpioInput &&other) noexcept
{
    if (this != &other) {
        deinit();
        pin_ = std::exchange(other.pin_, PIN_NONE);
        configured_ = std::exchange(other.configured_, false);
    }
    return *this;
}

Status GpioInput::init(PinId pin, GpioPull pull)
{
    if (pin < 0 || pin >= static_cast<PinId>(GPIO_NUM_MAX)) {
        return Status::InvalidArg;
    }

    deinit();

    const gpio_config_t io_cfg{
        .pin_bit_mask = 1ULL << static_cast<uint32_t>(pin),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = (pull == GpioPull::PullUp) ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en =
            (pull == GpioPull::PullDown) ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (const auto err = gpio_config(&io_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config(%d) input failed: %s", pin, esp_err_to_name(err));
        return from_esp_err(err);
    }

    pin_ = pin;
    configured_ = true;
    return Status::Ok;
}

void GpioInput::deinit() noexcept
{
    if (configured_) {
        gpio_reset_pin(static_cast<gpio_num_t>(pin_));
        pin_ = PIN_NONE;
        configured_ = false;
    }
}

std::optional<bool> GpioInput::read_level() const noexcept
{
    if (!configured_) {
        return std::nullopt;
    }
    return gpio_get_level(static_cast<gpio_num_t>(pin_)) != 0;
}

} // namespace HAL
