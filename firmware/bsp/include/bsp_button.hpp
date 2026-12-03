#pragma once

#include <cstdint>
#include <memory>

#include "bsp_pins.hpp"
#include "bsp_types.hpp"

namespace BSP {

inline constexpr uint32_t BUTTON_DEFAULT_DEBOUNCE_MS = 30;
inline constexpr uint32_t BUTTON_DEFAULT_LONG_PRESS_MS = 3000;

enum class ButtonEvent : uint8_t {
    None = 0,
    ShortPress,
    LongPress,
};

/**
 * @brief Board-level configuration for a push button (e.g., BOOT / provisioning key).
 */
struct ButtonConfig {
    PinId pin = Pins::PROVISION_BUTTON;
    bool active_low = Pins::PROVISION_BUTTON_ACTIVE_LOW;
    bool enable_internal_pull = true;
    uint32_t debounce_ms = BUTTON_DEFAULT_DEBOUNCE_MS;
    uint32_t long_press_ms = BUTTON_DEFAULT_LONG_PRESS_MS;
};

/**
 * @brief Platform-agnostic board-level button driver with debounce and long-press detection.
 */
class Button {
public:
    Button();
    ~Button();

    Button(const Button &) = delete;
    Button &operator=(const Button &) = delete;
    Button(Button &&other) noexcept;
    Button &operator=(Button &&other) noexcept;

    [[nodiscard]] Status init(const ButtonConfig &config = ButtonConfig{});
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept;
    [[nodiscard]] PinId pin() const noexcept;

    /**
     * @brief Read instantaneous logical pressed state (active_low applied).
     */
    [[nodiscard]] bool is_pressed() const noexcept;

    /**
     * @brief Return the latest debounced pressed state updated by update().
     */
    [[nodiscard]] bool is_debounced_pressed() const noexcept;

    /**
     * @brief Advance debounce and short/long-press state machine with monotonic time in ms.
     */
    [[nodiscard]] ButtonEvent update(uint32_t now_ms) noexcept;

    /**
     * @brief Reset debounce and press tracking state.
     */
    void reset() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace BSP
