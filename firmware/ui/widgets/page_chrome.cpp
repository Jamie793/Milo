#include "widgets/page_chrome.hpp"

#include <string>

#include "assets/milo_logo.hpp"
#include "core/theme/milo_theme.hpp"
#include "widgets/section_card.hpp"

namespace UI::Widgets {

namespace {

ButtonWidgets create_styled_button(lv_obj_t *parent,
                                   std::string_view label_text,
                                   uint32_t bg_hex,
                                   uint32_t fg_hex,
                                   int32_t height,
                                   int32_t radius)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_width(btn, LV_PCT(100));
    lv_obj_set_height(btn, height);
    lv_obj_set_style_bg_color(btn, Core::Theme::color(bg_hex), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(btn, radius, LV_PART_MAIN);
    lv_obj_set_style_border_width(btn, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(btn, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(btn, 12, LV_PART_MAIN);

    lv_obj_t *lbl = lv_label_create(btn);
    const std::string text_str{label_text};
    lv_label_set_text(lbl, text_str.c_str());
    lv_obj_set_style_text_font(lbl, Core::Theme::font_body(), LV_PART_MAIN);
    lv_obj_set_style_text_color(lbl, Core::Theme::color(fg_hex), LV_PART_MAIN);
    lv_obj_center(lbl);

    return ButtonWidgets{.button = btn, .label = lbl};
}

} // namespace

lv_obj_t *create_page(lv_obj_t *parent)
{
    lv_obj_t *page = lv_obj_create(parent);
    lv_obj_remove_style_all(page);
    lv_obj_set_size(page, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(page, Core::Theme::color(Core::Theme::BACKGROUND_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(page, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_row(page, 0, LV_PART_MAIN);
    lv_obj_set_scrollable(page, false);
    return page;
}

lv_obj_t *create_page_header(lv_obj_t *parent,
                             std::string_view title,
                             std::string_view badge_text,
                             uint32_t badge_bg_hex,
                             uint32_t badge_fg_hex)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_width(bar, LV_PCT(100));
    lv_obj_set_height(bar, 46);
    lv_obj_set_style_bg_color(bar, Core::Theme::color(Core::Theme::BACKGROUND_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(bar, Core::Theme::PAGE_GUTTER, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(bar, 6, LV_PART_MAIN);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(bar, false);

    lv_obj_t *title_lbl = lv_label_create(bar);
    const std::string title_str{title};
    lv_label_set_text(title_lbl, title_str.c_str());
    lv_obj_set_style_text_font(title_lbl, Core::Theme::font_title(), LV_PART_MAIN);
    lv_obj_set_style_text_color(title_lbl, Core::Theme::color(Core::Theme::TEXT_PRIMARY_HEX), LV_PART_MAIN);

    if (!badge_text.empty()) {
        (void)create_pill_badge(bar, badge_text, badge_bg_hex, badge_fg_hex);
    }

    return bar;
}

lv_obj_t *create_page_body(lv_obj_t *parent)
{
    lv_obj_t *body = lv_obj_create(parent);
    lv_obj_remove_style_all(body);
    lv_obj_set_width(body, LV_PCT(100));
    lv_obj_set_flex_grow(body, 1);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(body, Core::Theme::PAGE_GUTTER, LV_PART_MAIN);
    lv_obj_set_style_pad_right(body, Core::Theme::PAGE_GUTTER, LV_PART_MAIN);
    lv_obj_set_style_pad_top(body, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(body, 16, LV_PART_MAIN);
    lv_obj_set_style_pad_row(body, 12, LV_PART_MAIN);
    lv_obj_set_scrollable(body, true);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(body, LV_SCROLLBAR_MODE_AUTO);
    return body;
}

lv_obj_t *create_action_dock(lv_obj_t *parent)
{
    lv_obj_t *dock = lv_obj_create(parent);
    lv_obj_remove_style_all(dock);
    lv_obj_set_width(dock, LV_PCT(100));
    lv_obj_set_height(dock, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(dock, Core::Theme::color(Core::Theme::SURFACE_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(dock, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(dock, Core::Theme::color(Core::Theme::BORDER_HEX), LV_PART_MAIN);
    lv_obj_set_style_border_width(dock, 1, LV_PART_MAIN);
    lv_obj_set_style_border_side(dock, LV_BORDER_SIDE_TOP, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(dock, Core::Theme::PAGE_GUTTER, LV_PART_MAIN);
    lv_obj_set_style_pad_top(dock, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(dock, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_row(dock, 6, LV_PART_MAIN);
    lv_obj_set_flex_flow(dock, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(dock, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scrollable(dock, false);
    return dock;
}

ButtonWidgets create_primary_button(lv_obj_t *parent, std::string_view label_text)
{
    return create_styled_button(
        parent, label_text, Core::Theme::PRIMARY_HEX, Core::Theme::WHITE_HEX, 42, 14);
}

ButtonWidgets create_quiet_button(lv_obj_t *parent, std::string_view label_text)
{
    return create_styled_button(
        parent, label_text, Core::Theme::PRIMARY_SOFT_HEX, Core::Theme::PRIMARY_HEX, 38, 12);
}

ButtonWidgets create_danger_button(lv_obj_t *parent, std::string_view label_text)
{
    return create_styled_button(
        parent, label_text, Core::Theme::DANGER_SOFT_HEX, Core::Theme::DANGER_HEX, 40, 12);
}

lv_obj_t *create_milo_avatar(lv_obj_t *parent, int32_t size, int32_t radius)
{
    lv_obj_t *frame = lv_obj_create(parent);
    lv_obj_remove_style_all(frame);
    lv_obj_set_size(frame, size, size);
    lv_obj_set_style_bg_color(frame, Core::Theme::color(Core::Theme::SKY_SOFT_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(frame, Core::Theme::color(Core::Theme::WHITE_HEX), LV_PART_MAIN);
    lv_obj_set_style_border_width(frame, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(frame, radius, LV_PART_MAIN);
    if (size > 56) {
        lv_obj_set_style_clip_corner(frame, true, LV_PART_MAIN);
    }
    lv_obj_set_scrollable(frame, false);

    lv_obj_t *img = lv_image_create(frame);
    const lv_image_dsc_t &dsc = (size <= 56) ? Assets::milo_logo_48() : Assets::milo_logo_96();
    lv_image_set_src(img, &dsc);
    lv_obj_center(img);
    return frame;
}

} // namespace UI::Widgets
