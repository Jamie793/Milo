#include "features/home/home_page.hpp"

#include <string>
#include <string_view>

#include "core/theme/milo_theme.hpp"
#include "widgets/page_chrome.hpp"
#include "widgets/section_card.hpp"

namespace UI::Features::Home {

namespace {

void sync_label_text(lv_obj_t *lbl, std::string_view expected)
{
    if (lbl == nullptr) {
        return;
    }
    const char *cur = lv_label_get_text(lbl);
    if (cur == nullptr || std::string_view{cur} != expected) {
        const std::string s{expected};
        lv_label_set_text(lbl, s.c_str());
    }
}

} // namespace

void HomePage::build(lv_obj_t *parent, HomeViewModel &view_model)
{
    using namespace Core::Theme;

    view_model_ = &view_model;
    root_ = Widgets::create_page(parent);

    // Header bar
    lv_obj_t *header = lv_obj_create(root_);
    lv_obj_remove_style_all(header);
    lv_obj_set_width(header, LV_PCT(100));
    lv_obj_set_height(header, 46);
    lv_obj_set_style_bg_color(header, color(BACKGROUND_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(header, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(header, PAGE_GUTTER, LV_PART_MAIN);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(header, false);

    lv_obj_t *title = lv_label_create(header);
    lv_label_set_text(title, "Milo 米诺");
    lv_obj_set_style_text_font(title, font_title(), LV_PART_MAIN);
    lv_obj_set_style_text_color(title, color(TEXT_PRIMARY_HEX), LV_PART_MAIN);

    status_badge_ = Widgets::create_pill_badge(header, "在线", MINT_SOFT_HEX, MINT_HEX);

    // Body
    lv_obj_t *body = Widgets::create_page_body(root_);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(body, 12, LV_PART_MAIN);

    // Hero welcome card with Milo logo
    lv_obj_t *hero = lv_obj_create(body);
    lv_obj_remove_style_all(hero);
    lv_obj_set_width(hero, LV_PCT(100));
    lv_obj_set_height(hero, LV_SIZE_CONTENT);
    apply_hero_gradient(hero);
    lv_obj_set_style_border_color(hero, color(BORDER_HEX), LV_PART_MAIN);
    lv_obj_set_style_border_width(hero, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(hero, HERO_RADIUS, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(hero, 16, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(hero, 18, LV_PART_MAIN);
    lv_obj_set_style_pad_row(hero, 8, LV_PART_MAIN);
    lv_obj_set_flex_flow(hero, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(hero, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(hero, false);

    (void)Widgets::create_milo_avatar(hero, 100, 26);
    (void)Widgets::create_pill_badge(hero, "很高兴认识你", SURFACE_HEX, PRIMARY_HEX);

    lv_obj_t *hello = lv_label_create(hero);
    lv_label_set_text(hello, "你好，我是米诺");
    lv_obj_set_style_text_font(hello, font_title(), LV_PART_MAIN);
    lv_obj_set_style_text_color(hello, color(TEXT_PRIMARY_HEX), LV_PART_MAIN);

    lv_obj_t *desc = lv_label_create(hero);
    lv_label_set_text(desc, "你的智能语音桌面伙伴，随时陪你聊天。");
    lv_label_set_long_mode(desc, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(desc, LV_PCT(100));
    lv_obj_set_style_text_align(desc, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_font(desc, font_body(), LV_PART_MAIN);
    lv_obj_set_style_text_color(desc, color(TEXT_SECONDARY_HEX), LV_PART_MAIN);

    // Status & wake word info card
    lv_obj_t *info_card = lv_obj_create(body);
    lv_obj_remove_style_all(info_card);
    lv_obj_set_width(info_card, LV_PCT(100));
    lv_obj_set_height(info_card, LV_SIZE_CONTENT);
    apply_card_surface(info_card, CARD_RADIUS);
    lv_obj_set_style_pad_hor(info_card, 14, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(info_card, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_row(info_card, 5, LV_PART_MAIN);
    lv_obj_set_flex_flow(info_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(info_card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(info_card, false);

    status_label_ = lv_label_create(info_card);
    lv_obj_set_style_text_font(status_label_, font_body(), LV_PART_MAIN);
    lv_obj_set_style_text_color(status_label_, color(PRIMARY_HEX), LV_PART_MAIN);

    lv_obj_t *wake_hint = lv_label_create(info_card);
    lv_label_set_text(wake_hint, "说「你好米诺」唤醒我");
    lv_obj_set_style_text_font(wake_hint, font_small(), LV_PART_MAIN);
    lv_obj_set_style_text_color(wake_hint, color(TEXT_SECONDARY_HEX), LV_PART_MAIN);

    meta_label_ = lv_label_create(info_card);
    lv_obj_set_style_text_font(meta_label_, font_small(), LV_PART_MAIN);
    lv_obj_set_style_text_color(meta_label_, color(TEXT_SECONDARY_HEX), LV_PART_MAIN);

    // Bottom action dock to enter settings directly on-device
    lv_obj_t *dock = Widgets::create_action_dock(root_);
    const auto cfg_btn = Widgets::create_quiet_button(dock, "设备设置");
    lv_obj_add_event_cb(
        cfg_btn.button, &HomePage::on_open_settings_clicked, LV_EVENT_CLICKED, this);

    // Bind UDF state stream -> pure render
    view_model_->observe_state([this](const HomeState &state) { render(state); });
}

void HomePage::render(const HomeState &state)
{
    sync_label_text(status_label_, state.status_text);
    sync_label_text(status_badge_, state.badge_text);
    if (meta_label_ != nullptr) {
        const std::string id_str = state.info.device_id.empty() ? "Milo" : state.info.device_id;
        const std::string fw_str = state.info.fw.empty() ? "-" : state.info.fw;
        const std::string meta = id_str + "  ·  固件 " + fw_str;
        sync_label_text(meta_label_, meta);
    }
}

void HomePage::on_open_settings_clicked(lv_event_t *e)
{
    auto *self = static_cast<HomePage *>(lv_event_get_user_data(e));
    if (self != nullptr && self->view_model_ != nullptr) {
        self->view_model_->dispatch(HomeIntent{OpenSettingsClicked{}});
    }
}

} // namespace UI::Features::Home
