#pragma once

#include <cstdint>
#include <optional>

#include "hal_types.hpp"

namespace HAL {

enum class GpioPull : uint8_t {
    Floating = 0,
    PullUp,
    PullDown,
};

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

/**
 * @brief Platform-agnostic RAII interface for a digital input GPIO pin.
 */
class GpioInput {
public:
    GpioInput() = default;
    ~GpioInput();

    GpioInput(const GpioInput &) = delete;
    GpioInput &operator=(const GpioInput &) = delete;
    GpioInput(GpioInput &&other) noexcept;
    GpioInput &operator=(GpioInput &&other) noexcept;

    [[nodiscard]] Status init(PinId pin, GpioPull pull = GpioPull::Floating);
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept { return configured_; }
    [[nodiscard]] PinId pin() const noexcept { return pin_; }

    [[nodiscard]] std::optional<bool> read_level() const noexcept;

private:
    PinId pin_ = PIN_NONE;
    bool configured_ = false;
};

} // namespace HAL
