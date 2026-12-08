#pragma once

#include <cstdint>
#include <string_view>

#include "lvgl.h"

#include "core/theme/milo_theme.hpp"

namespace UI::Widgets {

[[nodiscard]] lv_obj_t *create_pill_badge(lv_obj_t *parent,
                                          std::string_view text,
                                          uint32_t bg_hex,
                                          uint32_t fg_hex = Core::Theme::TEXT_PRIMARY_HEX);

[[nodiscard]] lv_obj_t *create_divider(lv_obj_t *parent);

/**
 * @brief Create a Milo SectionCard (badge + title + divider + body container).
 * @return The inner body container where child widgets should be added.
 */
[[nodiscard]] lv_obj_t *create_section_card(lv_obj_t *parent,
                                            std::string_view badge_text,
                                            std::string_view title,
                                            uint32_t badge_bg_hex);

} // namespace UI::Widgets
