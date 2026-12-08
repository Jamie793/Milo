#pragma once

#include <cstdint>

#include "lvgl.h"

#include "assets/milo_font.hpp"

namespace UI::Core::Theme {

// Exact Milo warm cream/rose color palette matching app/src/core/theme/milo_theme.hpp
inline constexpr uint32_t BACKGROUND_HEX = 0xFFF8F5;
inline constexpr uint32_t SURFACE_HEX = 0xFFFDFA;
inline constexpr uint32_t SURFACE_WARM_HEX = 0xFFF1ED;
inline constexpr uint32_t BORDER_HEX = 0xEFDDD9;
inline constexpr uint32_t CONTROL_BORDER_HEX = 0xA38692;

inline constexpr uint32_t PRIMARY_HEX = 0xB03457;
inline constexpr uint32_t PRIMARY_SOFT_HEX = 0xFBE3EB;
inline constexpr uint32_t PEACH_HEX = 0xFFF1DC;
inline constexpr uint32_t HERO_GRAD_START_HEX = 0xFFE8EF;
inline constexpr uint32_t HERO_GRAD_END_HEX = 0xFFF1DC;
inline constexpr uint32_t MINT_HEX = 0x256C57;
inline constexpr uint32_t MINT_SOFT_HEX = 0xE1F3EB;
inline constexpr uint32_t BUTTER_HEX = 0xF2D998;
inline constexpr uint32_t BUTTER_SOFT_HEX = 0xFFF5DA;
inline constexpr uint32_t LAVENDER_HEX = 0x5F4C8F;
inline constexpr uint32_t LAVENDER_SOFT_HEX = 0xF1EBFC;
inline constexpr uint32_t SKY_SOFT_HEX = 0xE7F4FC;
inline constexpr uint32_t DANGER_HEX = 0xA62840;
inline constexpr uint32_t DANGER_SOFT_HEX = 0xFDE9ED;

inline constexpr uint32_t TEXT_PRIMARY_HEX = 0x402C35;
inline constexpr uint32_t TEXT_SECONDARY_HEX = 0x705762;
inline constexpr uint32_t WHITE_HEX = 0xFFFFFF;

inline constexpr int32_t CARD_RADIUS = 16;
inline constexpr int32_t HERO_RADIUS = 20;
inline constexpr int32_t INPUT_RADIUS = 12;
inline constexpr int32_t PILL_RADIUS = LV_RADIUS_CIRCLE;
inline constexpr int32_t PAGE_GUTTER = 12;

[[nodiscard]] inline lv_color_t color(uint32_t hex) noexcept
{
    return lv_color_hex(hex);
}

[[nodiscard]] inline const lv_font_t *font_small() noexcept
{
    return &Assets::font_regular_12();
}

[[nodiscard]] inline const lv_font_t *font_body() noexcept
{
    return &Assets::font_regular_14();
}

[[nodiscard]] inline const lv_font_t *font_title() noexcept
{
    return &Assets::font_semibold_18();
}

inline void apply_hero_gradient(lv_obj_t *obj) noexcept
{
    lv_obj_set_style_bg_color(obj, color(HERO_GRAD_START_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(obj, color(HERO_GRAD_END_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(obj, LV_GRAD_DIR_HOR, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_PART_MAIN);
}

inline void apply_card_surface(lv_obj_t *obj, int32_t radius = CARD_RADIUS) noexcept
{
    lv_obj_set_style_bg_color(obj, color(SURFACE_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(obj, color(BORDER_HEX), LV_PART_MAIN);
    lv_obj_set_style_border_width(obj, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(obj, radius, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(obj, 0, LV_PART_MAIN);
}

[[nodiscard]] inline constexpr lv_style_selector_t sel(lv_part_t part, lv_state_t state) noexcept
{
    return static_cast<lv_style_selector_t>(part) | static_cast<lv_style_selector_t>(state);
}

inline void apply_input_style(lv_obj_t *ta) noexcept
{
    lv_obj_set_style_bg_color(ta, color(SURFACE_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(ta, color(CONTROL_BORDER_HEX), LV_PART_MAIN);
    lv_obj_set_style_border_width(ta, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(ta, color(PRIMARY_HEX), sel(LV_PART_MAIN, LV_STATE_FOCUSED));
    lv_obj_set_style_border_width(ta, 2, sel(LV_PART_MAIN, LV_STATE_FOCUSED));
    lv_obj_set_style_radius(ta, INPUT_RADIUS, LV_PART_MAIN);
    lv_obj_set_style_text_font(ta, font_body(), LV_PART_MAIN);
    lv_obj_set_style_text_color(ta, color(TEXT_PRIMARY_HEX), LV_PART_MAIN);
    lv_obj_set_style_text_color(ta, color(TEXT_SECONDARY_HEX), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_pad_hor(ta, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(ta, 8, LV_PART_MAIN);
}

inline void apply_switch_style(lv_obj_t *sw) noexcept
{
    lv_obj_set_style_bg_color(sw, color(BORDER_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_color(sw, color(PRIMARY_HEX), sel(LV_PART_INDICATOR, LV_STATE_CHECKED));
    lv_obj_set_style_bg_color(sw, color(WHITE_HEX), LV_PART_KNOB);
}

inline void apply_slider_style(lv_obj_t *slider) noexcept
{
    lv_obj_set_style_bg_color(slider, color(PRIMARY_SOFT_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, color(PRIMARY_HEX), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, color(PRIMARY_HEX), LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 4, LV_PART_KNOB);
    lv_obj_set_height(slider, 8);
}

inline void apply_checkbox_style(lv_obj_t *cb) noexcept
{
    lv_obj_set_style_text_font(cb, font_body(), LV_PART_MAIN);
    lv_obj_set_style_text_color(cb, color(TEXT_PRIMARY_HEX), LV_PART_MAIN);
    lv_obj_set_style_border_color(cb, color(CONTROL_BORDER_HEX), LV_PART_INDICATOR);
    lv_obj_set_style_border_width(cb, 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(cb, color(SURFACE_HEX), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(cb, color(PRIMARY_HEX), sel(LV_PART_INDICATOR, LV_STATE_CHECKED));
    lv_obj_set_style_border_color(cb, color(PRIMARY_HEX), sel(LV_PART_INDICATOR, LV_STATE_CHECKED));
    lv_obj_set_style_radius(cb, 5, LV_PART_INDICATOR);
}

inline void apply_chip_style(lv_obj_t *btn, lv_obj_t *label, bool selected) noexcept
{
    lv_obj_set_style_bg_color(btn, color(selected ? PRIMARY_SOFT_HEX : SURFACE_WARM_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(btn, color(selected ? PRIMARY_HEX : BORDER_HEX), LV_PART_MAIN);
    lv_obj_set_style_border_width(btn, selected ? 2 : 1, LV_PART_MAIN);
    lv_obj_set_style_radius(btn, PILL_RADIUS, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(btn, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(btn, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(btn, 6, LV_PART_MAIN);
    lv_obj_set_style_text_font(label, font_small(), LV_PART_MAIN);
    lv_obj_set_style_text_color(label, color(selected ? PRIMARY_HEX : TEXT_PRIMARY_HEX), LV_PART_MAIN);
}

} // namespace UI::Core::Theme
