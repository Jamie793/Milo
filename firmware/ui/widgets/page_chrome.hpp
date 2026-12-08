#pragma once

#include <cstdint>
#include <string_view>

#include "lvgl.h"

namespace UI::Widgets {

struct ButtonWidgets {
    lv_obj_t *button = nullptr;
    lv_obj_t *label = nullptr;
};

[[nodiscard]] lv_obj_t *create_page(lv_obj_t *parent);

[[nodiscard]] lv_obj_t *create_page_header(lv_obj_t *parent,
                                           std::string_view title,
                                           std::string_view badge_text = {},
                                           uint32_t badge_bg_hex = 0,
                                           uint32_t badge_fg_hex = 0);

[[nodiscard]] lv_obj_t *create_page_body(lv_obj_t *parent);

[[nodiscard]] lv_obj_t *create_action_dock(lv_obj_t *parent);

[[nodiscard]] ButtonWidgets create_primary_button(lv_obj_t *parent, std::string_view label_text);

[[nodiscard]] ButtonWidgets create_quiet_button(lv_obj_t *parent, std::string_view label_text);

[[nodiscard]] ButtonWidgets create_danger_button(lv_obj_t *parent, std::string_view label_text);

[[nodiscard]] lv_obj_t *create_milo_avatar(lv_obj_t *parent, int32_t size, int32_t radius);

} // namespace UI::Widgets
