#pragma once

#include <string_view>

#include "lvgl.h"

namespace UI::Widgets {

struct FieldWidgets {
    lv_obj_t *container = nullptr;
    lv_obj_t *textarea = nullptr;
};

[[nodiscard]] FieldWidgets create_labeled_field(lv_obj_t *parent,
                                                std::string_view label,
                                                std::string_view initial_text,
                                                std::string_view placeholder,
                                                lv_event_cb_t on_focus = nullptr,
                                                void *user_data = nullptr);

[[nodiscard]] FieldWidgets create_secret_field(lv_obj_t *parent,
                                               std::string_view label,
                                               std::string_view initial_text,
                                               bool is_already_set,
                                               lv_event_cb_t on_focus = nullptr,
                                               void *user_data = nullptr);

} // namespace UI::Widgets
