#pragma once

#include <cstdint>
#include <memory>

#include "hal_types.hpp"

namespace HAL {

struct PwmConfig {
    PinId pin = PIN_NONE;
    int timer = 0;
    int channel = 0;
    uint32_t freq_hz = 5000;
    bool active_high = true;
    uint8_t initial_percent = 0;
};

/**
 * @brief Platform-agnostic RAII interface for a PWM output channel (e.g., LCD backlight).
 */
class PwmChannel {
public:
    PwmChannel();
    ~PwmChannel();

    PwmChannel(const PwmChannel &) = delete;
    PwmChannel &operator=(const PwmChannel &) = delete;
    PwmChannel(PwmChannel &&other) noexcept;
    PwmChannel &operator=(PwmChannel &&other) noexcept;

    [[nodiscard]] Status init(const PwmConfig &config);
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept;
    [[nodiscard]] Status set_duty_percent(uint8_t percent) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace HAL
