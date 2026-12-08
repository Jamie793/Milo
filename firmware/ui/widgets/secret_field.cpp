#include "widgets/secret_field.hpp"

#include <string>

#include "core/theme/milo_theme.hpp"
#include "widgets/section_card.hpp"

namespace UI::Widgets {

namespace {

void on_eye_clicked(lv_event_t *e)
{
    auto *ta = static_cast<lv_obj_t *>(lv_event_get_user_data(e));
    auto *btn = static_cast<lv_obj_t *>(lv_event_get_target(e));
    if (ta == nullptr || btn == nullptr) {
        return;
    }
    const bool show_plain = lv_textarea_get_password_mode(ta);
    lv_textarea_set_password_mode(ta, !show_plain);

    lv_obj_set_style_bg_color(
        btn,
        Core::Theme::color(show_plain ? Core::Theme::PRIMARY_SOFT_HEX : Core::Theme::SURFACE_WARM_HEX),
        LV_PART_MAIN);
    if (lv_obj_t *lbl = lv_obj_get_child(btn, 0); lbl != nullptr) {
        lv_label_set_text(lbl, show_plain ? LV_SYMBOL_EYE_CLOSE : LV_SYMBOL_EYE_OPEN);
        lv_obj_set_style_text_color(
            lbl,
            Core::Theme::color(show_plain ? Core::Theme::PRIMARY_HEX : Core::Theme::TEXT_PRIMARY_HEX),
            LV_PART_MAIN);
    }
}

} // namespace

FieldWidgets create_labeled_field(lv_obj_t *parent,
                                  std::string_view label,
                                  std::string_view initial_text,
                                  std::string_view placeholder,
                                  lv_event_cb_t on_focus,
                                  void *user_data)
{
    lv_obj_t *col = lv_obj_create(parent);
    lv_obj_remove_style_all(col);
    lv_obj_set_width(col, LV_PCT(100));
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(col, 4, LV_PART_MAIN);
    lv_obj_set_scrollable(col, false);

    lv_obj_t *lbl = lv_label_create(col);
    const std::string label_str{label};
    lv_label_set_text(lbl, label_str.c_str());
    lv_obj_set_style_text_font(lbl, Core::Theme::font_small(), LV_PART_MAIN);
    lv_obj_set_style_text_color(lbl, Core::Theme::color(Core::Theme::TEXT_SECONDARY_HEX), LV_PART_MAIN);

    lv_obj_t *ta = lv_textarea_create(col);
    lv_textarea_set_one_line(ta, true);
    lv_obj_set_width(ta, LV_PCT(100));
    Core::Theme::apply_input_style(ta);
    const std::string init_str{initial_text};
    const std::string ph_str{placeholder};
    lv_textarea_set_text(ta, init_str.c_str());
    lv_textarea_set_placeholder_text(ta, ph_str.c_str());
    if (on_focus != nullptr) {
        lv_obj_add_event_cb(ta, on_focus, LV_EVENT_FOCUSED, user_data);
    }

    return FieldWidgets{.container = col, .textarea = ta};
}

FieldWidgets create_secret_field(lv_obj_t *parent,
                                 std::string_view label,
                                 std::string_view initial_text,
                                 bool is_already_set,
                                 lv_event_cb_t on_focus,
                                 void *user_data)
{
    lv_obj_t *col = lv_obj_create(parent);
    lv_obj_remove_style_all(col);
    lv_obj_set_width(col, LV_PCT(100));
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(col, 4, LV_PART_MAIN);
    lv_obj_set_scrollable(col, false);

    lv_obj_t *lbl_row = lv_obj_create(col);
    lv_obj_remove_style_all(lbl_row);
    lv_obj_set_width(lbl_row, LV_PCT(100));
    lv_obj_set_height(lbl_row, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(lbl_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(lbl_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(lbl_row, false);

    lv_obj_t *lbl = lv_label_create(lbl_row);
    const std::string label_str{label};
    lv_label_set_text(lbl, label_str.c_str());
    lv_obj_set_style_text_font(lbl, Core::Theme::font_small(), LV_PART_MAIN);
    lv_obj_set_style_text_color(lbl, Core::Theme::color(Core::Theme::TEXT_SECONDARY_HEX), LV_PART_MAIN);

    if (is_already_set) {
        (void)create_pill_badge(
            lbl_row, "已设置", Core::Theme::MINT_SOFT_HEX, Core::Theme::MINT_HEX);
    }

    lv_obj_t *input_row = lv_obj_create(col);
    lv_obj_remove_style_all(input_row);
    lv_obj_set_width(input_row, LV_PCT(100));
    lv_obj_set_height(input_row, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(input_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(input_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(input_row, 6, LV_PART_MAIN);
    lv_obj_set_scrollable(input_row, false);

    lv_obj_t *ta = lv_textarea_create(input_row);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_password_mode(ta, true);
    lv_obj_set_flex_grow(ta, 1);
    Core::Theme::apply_input_style(ta);
    const std::string init_str{initial_text};
    lv_textarea_set_text(ta, init_str.c_str());
    lv_textarea_set_placeholder_text(ta, is_already_set ? "留空保持原密码" : "请输入");
    if (on_focus != nullptr) {
        lv_obj_add_event_cb(ta, on_focus, LV_EVENT_FOCUSED, user_data);
    }

    lv_obj_t *eye_btn = lv_button_create(input_row);
    lv_obj_set_size(eye_btn, 38, 36);
    lv_obj_set_style_bg_color(eye_btn, Core::Theme::color(Core::Theme::SURFACE_WARM_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(eye_btn, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(eye_btn, Core::Theme::color(Core::Theme::BORDER_HEX), LV_PART_MAIN);
    lv_obj_set_style_border_width(eye_btn, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(eye_btn, 10, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(eye_btn, 0, LV_PART_MAIN);

    lv_obj_t *eye_lbl = lv_label_create(eye_btn);
    lv_label_set_text(eye_lbl, LV_SYMBOL_EYE_OPEN);
    lv_obj_set_style_text_font(eye_lbl, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(eye_lbl, Core::Theme::color(Core::Theme::TEXT_PRIMARY_HEX), LV_PART_MAIN);
    lv_obj_center(eye_lbl);

    lv_obj_add_event_cb(eye_btn, &on_eye_clicked, LV_EVENT_CLICKED, ta);

    return FieldWidgets{.container = col, .textarea = ta};
}

} // namespace UI::Widgets
