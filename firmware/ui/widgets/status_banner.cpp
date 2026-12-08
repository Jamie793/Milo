#include "widgets/status_banner.hpp"

#include <string>

#include "core/theme/milo_theme.hpp"

namespace UI::Widgets {

void StatusBanner::create(lv_obj_t *parent)
{
    container_ = lv_obj_create(parent);
    lv_obj_remove_style_all(container_);
    lv_obj_set_width(container_, LV_PCT(100));
    lv_obj_set_height(container_, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(container_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(container_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(container_, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(container_, 7, LV_PART_MAIN);
    lv_obj_set_style_pad_column(container_, 8, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(container_, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(container_, Core::Theme::color(Core::Theme::BORDER_HEX), LV_PART_MAIN);
    lv_obj_set_style_border_width(container_, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(container_, 12, LV_PART_MAIN);
    lv_obj_set_scrollable(container_, false);

    icon_ = lv_label_create(container_);
    lv_obj_set_size(icon_, 20, 20);
    lv_obj_set_style_text_align(icon_, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_font(icon_, Core::Theme::font_small(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(icon_, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(icon_, Core::Theme::PILL_RADIUS, LV_PART_MAIN);
    lv_obj_set_style_pad_top(icon_, 2, LV_PART_MAIN);

    label_ = lv_label_create(container_);
    lv_label_set_long_mode(label_, LV_LABEL_LONG_WRAP);
    lv_obj_set_flex_grow(label_, 1);
    lv_obj_set_style_text_font(label_, Core::Theme::font_small(), LV_PART_MAIN);

    hide();
}

void StatusBanner::show(std::string_view message, bool is_error)
{
    if (container_ == nullptr || icon_ == nullptr || label_ == nullptr) {
        return;
    }

    const uint32_t bg = is_error ? Core::Theme::DANGER_SOFT_HEX : Core::Theme::BUTTER_SOFT_HEX;
    const uint32_t fg = is_error ? Core::Theme::DANGER_HEX : Core::Theme::TEXT_PRIMARY_HEX;
    const uint32_t icon_bg = is_error ? Core::Theme::DANGER_HEX : Core::Theme::BUTTER_HEX;
    const uint32_t icon_fg = is_error ? Core::Theme::WHITE_HEX : Core::Theme::TEXT_PRIMARY_HEX;

    lv_obj_set_style_bg_color(container_, Core::Theme::color(bg), LV_PART_MAIN);
    lv_obj_set_style_bg_color(icon_, Core::Theme::color(icon_bg), LV_PART_MAIN);
    lv_obj_set_style_text_color(icon_, Core::Theme::color(icon_fg), LV_PART_MAIN);
    lv_label_set_text(icon_, is_error ? "!" : "i");

    lv_obj_set_style_text_color(label_, Core::Theme::color(fg), LV_PART_MAIN);
    const std::string msg_str{message};
    lv_label_set_text(label_, msg_str.c_str());

    lv_obj_set_hidden(container_, false);
}

void StatusBanner::hide()
{
    if (container_ != nullptr) {
        lv_obj_set_hidden(container_, true);
    }
}

} // namespace UI::Widgets
