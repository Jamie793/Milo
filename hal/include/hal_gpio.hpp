#pragma once

#include "hal_types.hpp"

namespace HAL {

/**
 * @brief Platform-agnostic RAII interface for a digital output GPIO pin.
 */
class GpioOutput {
public:
    GpioOutput() = default;
    ~GpioOutput();

    GpioOutput(const GpioOutput &) = delete;
    GpioOutput &operator=(const GpioOutput &) = delete;
    GpioOutput(GpioOutput &&other) noexcept;
    GpioOutput &operator=(GpioOutput &&other) noexcept;

    [[nodiscard]] Status init(PinId pin, bool initial_level = false);
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept { return configured_; }
    [[nodiscard]] PinId pin() const noexcept { return pin_; }

    [[nodiscard]] Status set_level(bool high) noexcept;

private:
    PinId pin_ = PIN_NONE;
    bool configured_ = false;
};

} // namespace HAL
