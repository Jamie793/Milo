#include "widgets/section_card.hpp"

#include <string>

namespace UI::Widgets {

lv_obj_t *create_pill_badge(lv_obj_t *parent,
                            std::string_view text,
                            uint32_t bg_hex,
                            uint32_t fg_hex)
{
    lv_obj_t *badge = lv_label_create(parent);
    const std::string text_str{text};
    lv_label_set_text(badge, text_str.c_str());
    lv_obj_set_style_text_font(badge, Core::Theme::font_small(), LV_PART_MAIN);
    lv_obj_set_style_text_color(badge, Core::Theme::color(fg_hex), LV_PART_MAIN);
    lv_obj_set_style_bg_color(badge, Core::Theme::color(bg_hex), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(badge, Core::Theme::PILL_RADIUS, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(badge, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(badge, 3, LV_PART_MAIN);
    return badge;
}

lv_obj_t *create_divider(lv_obj_t *parent)
{
    lv_obj_t *line = lv_obj_create(parent);
    lv_obj_remove_style_all(line);
    lv_obj_set_width(line, LV_PCT(100));
    lv_obj_set_height(line, 1);
    lv_obj_set_style_bg_color(line, Core::Theme::color(Core::Theme::BORDER_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, LV_PART_MAIN);
    return line;
}

lv_obj_t *create_section_card(lv_obj_t *parent,
                              std::string_view badge_text,
                              std::string_view title,
                              uint32_t badge_bg_hex)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_remove_style_all(card);
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    Core::Theme::apply_card_surface(card, Core::Theme::CARD_RADIUS);
    lv_obj_set_style_pad_all(card, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_row(card, 10, LV_PART_MAIN);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scrollable(card, false);

    lv_obj_t *header = lv_obj_create(card);
    lv_obj_remove_style_all(header);
    lv_obj_set_width(header, LV_PCT(100));
    lv_obj_set_height(header, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(header, 8, LV_PART_MAIN);
    lv_obj_set_scrollable(header, false);

    (void)create_pill_badge(header, badge_text, badge_bg_hex, Core::Theme::TEXT_PRIMARY_HEX);

    lv_obj_t *title_lbl = lv_label_create(header);
    const std::string title_str{title};
    lv_label_set_text(title_lbl, title_str.c_str());
    lv_obj_set_style_text_font(title_lbl, Core::Theme::font_body(), LV_PART_MAIN);
    lv_obj_set_style_text_color(title_lbl, Core::Theme::color(Core::Theme::TEXT_PRIMARY_HEX), LV_PART_MAIN);
    lv_obj_set_flex_grow(title_lbl, 1);

    (void)create_divider(card);

    lv_obj_t *body = lv_obj_create(card);
    lv_obj_remove_style_all(body);
    lv_obj_set_width(body, LV_PCT(100));
    lv_obj_set_height(body, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(body, 10, LV_PART_MAIN);
    lv_obj_set_scrollable(body, false);

    return body;
}

} // namespace UI::Widgets
