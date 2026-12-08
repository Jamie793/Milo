#pragma once

#include <string_view>

#include "lvgl.h"

namespace UI::Widgets {

class StatusBanner {
public:
    void create(lv_obj_t *parent);
    void show(std::string_view message, bool is_error = false);
    void hide();

private:
    lv_obj_t *container_ = nullptr;
    lv_obj_t *icon_ = nullptr;
    lv_obj_t *label_ = nullptr;
};

} // namespace UI::Widgets
