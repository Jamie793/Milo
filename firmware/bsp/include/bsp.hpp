#pragma once

#include <cstdint>

#include "bsp_button.hpp"
#include "bsp_display.hpp"
#include "bsp_mic.hpp"
#include "bsp_pins.hpp"
#include "bsp_speaker.hpp"
#include "bsp_types.hpp"

namespace BSP {

[[nodiscard]] constexpr ButtonConfig default_provision_button_config(
    uint32_t long_press_ms = BUTTON_DEFAULT_LONG_PRESS_MS) noexcept
{
    return ButtonConfig{
        .long_press_ms = long_press_ms,
    };
}

[[nodiscard]] constexpr MicConfig default_mic_config(
    uint32_t sample_rate = MIC_DEFAULT_SAMPLE_RATE) noexcept
{
    return MicConfig{
        .sample_rate = sample_rate,
    };
}

[[nodiscard]] constexpr SpeakerConfig default_speaker_config(
    uint32_t sample_rate = SPEAKER_DEFAULT_SAMPLE_RATE,
    uint8_t volume = SPEAKER_DEFAULT_VOLUME) noexcept
{
    return SpeakerConfig{
        .sample_rate = sample_rate,
        .volume = volume,
    };
}

[[nodiscard]] constexpr DisplayConfig default_display_config(
    DisplayRotation rotation = DisplayRotation::Deg0,
    uint8_t brightness = DISPLAY_DEFAULT_BRIGHTNESS) noexcept
{
    return DisplayConfig{
        .rotation = rotation,
        .initial_brightness = brightness,
    };
}

} // namespace BSP
