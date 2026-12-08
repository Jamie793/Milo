#pragma once

#include "lvgl.h"

#include "features/home/home_contract.hpp"
#include "features/home/home_view_model.hpp"

namespace UI::Features::Home {

/**
 * @brief Pure LVGL View for Home screen (MVVM + UDF).
 *
 * Renders HomeState and dispatches HomeIntent to HomeViewModel without holding business logic.
 */
class HomePage {
public:
    void build(lv_obj_t *parent, HomeViewModel &view_model);
    void render(const HomeState &state);

private:
    static void on_open_settings_clicked(lv_event_t *e);

    HomeViewModel *view_model_ = nullptr;
    lv_obj_t *root_ = nullptr;
    lv_obj_t *status_badge_ = nullptr;
    lv_obj_t *status_label_ = nullptr;
    lv_obj_t *meta_label_ = nullptr;
};

} // namespace UI::Features::Home
