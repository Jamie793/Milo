#include "features/config/config_page.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>

#include "core/theme/milo_theme.hpp"
#include "widgets/page_chrome.hpp"
#include "widgets/secret_field.hpp"
#include "widgets/section_card.hpp"

namespace UI::Features::Config {

namespace {

constexpr std::array<const char *, 3> TAB_TITLES = {"网络", "语音", "音频"};

enum class TextFieldId : uintptr_t {
    WifiSsid = 1,
    WifiPass,
    AbWsUrl,
    AbToken,
    LlmUrl,
    LlmKey,
    LlmModel,
    SttUrl,
    SttKey,
    SttModel,
    TtsUrl,
    TtsKey,
    TtsPrompt,
};

lv_obj_t *create_plain_col(lv_obj_t *parent, int32_t row_gap)
{
    lv_obj_t *col = lv_obj_create(parent);
    lv_obj_remove_style_all(col);
    lv_obj_set_width(col, LV_PCT(100));
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(col, row_gap, LV_PART_MAIN);
    lv_obj_set_scrollable(col, false);
    return col;
}

lv_obj_t *create_plain_row(lv_obj_t *parent, int32_t col_gap)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, col_gap, LV_PART_MAIN);
    lv_obj_set_scrollable(row, false);
    return row;
}

void sync_textarea(lv_obj_t *ta, std::string_view expected)
{
    if (ta == nullptr) {
        return;
    }
    const char *cur = lv_textarea_get_text(ta);
    if (cur == nullptr || std::string_view{cur} != expected) {
        const std::string s{expected};
        lv_textarea_set_text(ta, s.c_str());
    }
}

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

void sync_hidden(lv_obj_t *obj, bool hidden)
{
    if (obj == nullptr) {
        return;
    }
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) != hidden) {
        lv_obj_set_hidden(obj, hidden);
    }
}

void sync_checked(lv_obj_t *obj, bool checked)
{
    if (obj == nullptr) {
        return;
    }
    const bool has = lv_obj_has_state(obj, LV_STATE_CHECKED);
    if (checked && !has) {
        lv_obj_add_state(obj, LV_STATE_CHECKED);
    } else if (!checked && has) {
        lv_obj_remove_state(obj, LV_STATE_CHECKED);
    }
}

void sync_disabled(lv_obj_t *obj, bool disabled)
{
    if (obj == nullptr) {
        return;
    }
    const bool has = lv_obj_has_state(obj, LV_STATE_DISABLED);
    if (disabled && !has) {
        lv_obj_add_state(obj, LV_STATE_DISABLED);
    } else if (!disabled && has) {
        lv_obj_remove_state(obj, LV_STATE_DISABLED);
    }
}

void bind_field_intent(lv_obj_t *ta, TextFieldId id, lv_event_cb_t cb, void *ctx)
{
    if (ta == nullptr) {
        return;
    }
    lv_obj_set_user_data(ta, reinterpret_cast<void *>(static_cast<uintptr_t>(id)));
    lv_obj_add_event_cb(ta, cb, LV_EVENT_VALUE_CHANGED, ctx);
}

} // namespace

ConfigPage::~ConfigPage()
{
    if (scan_poll_timer_ != nullptr) {
        lv_timer_delete(scan_poll_timer_);
        scan_poll_timer_ = nullptr;
    }
    if (reset_modal_ != nullptr) {
        lv_obj_delete(reset_modal_);
        reset_modal_ = nullptr;
    }
}

void ConfigPage::build(lv_obj_t *parent, ConfigViewModel &view_model)
{
    view_model_ = &view_model;
    const auto &initial = view_model_->state();

    root_ = Widgets::create_page(parent);
    build_header(root_, initial);

    body_ = Widgets::create_page_body(root_);
    build_device_card(body_, initial);
    build_tab_bar(body_);
    build_network_tab(body_, initial);
    build_voice_tab(body_, initial);
    build_audio_tab(body_);

    build_action_dock(root_);
    build_keyboard(root_);

    scan_poll_timer_ = lv_timer_create(&ConfigPage::on_scan_poll_timer, 150, this);

    // Bind UDF state stream -> pure render
    view_model_->observe_state([this](const ConfigState &state) { render(state); });
}

void ConfigPage::build_header(lv_obj_t *parent, const ConfigState &initial)
{
    using namespace Core::Theme;

    lv_obj_t *header = lv_obj_create(parent);
    lv_obj_remove_style_all(header);
    lv_obj_set_width(header, LV_PCT(100));
    lv_obj_set_height(header, 46);
    lv_obj_set_style_bg_color(header, color(BACKGROUND_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(header, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(header, PAGE_GUTTER, LV_PART_MAIN);
    lv_obj_set_style_pad_column(header, 8, LV_PART_MAIN);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(header, false);

    lv_obj_t *left_group = lv_obj_create(header);
    lv_obj_remove_style_all(left_group);
    lv_obj_set_size(left_group, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(left_group, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left_group, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(left_group, 8, LV_PART_MAIN);
    lv_obj_set_scrollable(left_group, false);

    if (initial.allow_back) {
        const auto back_btn = Widgets::create_quiet_button(left_group, "返回");
        lv_obj_set_width(back_btn.button, LV_SIZE_CONTENT);
        lv_obj_set_height(back_btn.button, 30);
        lv_obj_set_style_pad_hor(back_btn.button, 10, LV_PART_MAIN);
        lv_obj_set_style_radius(back_btn.button, 10, LV_PART_MAIN);
        lv_obj_set_style_text_font(back_btn.label, font_small(), LV_PART_MAIN);
        lv_obj_add_event_cb(back_btn.button, &ConfigPage::on_back_clicked, LV_EVENT_CLICKED, this);
    }

    lv_obj_t *title_lbl = lv_label_create(left_group);
    lv_label_set_text(title_lbl, "设备设置");
    lv_obj_set_style_text_font(title_lbl, font_title(), LV_PART_MAIN);
    lv_obj_set_style_text_color(title_lbl, color(TEXT_PRIMARY_HEX), LV_PART_MAIN);

    (void)Widgets::create_pill_badge(
        header, initial.allow_back ? "本地设置" : "配网模式", LAVENDER_SOFT_HEX, LAVENDER_HEX);
}

void ConfigPage::build_device_card(lv_obj_t *parent, const ConfigState &initial)
{
    using namespace Core::Theme;

    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_remove_style_all(card);
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, color(SURFACE_WARM_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(card, color(BORDER_HEX), LV_PART_MAIN);
    lv_obj_set_style_border_width(card, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(card, CARD_RADIUS, LV_PART_MAIN);
    lv_obj_set_style_pad_all(card, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_column(card, 10, LV_PART_MAIN);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(card, false);

    (void)Widgets::create_milo_avatar(card, 48, 14);

    lv_obj_t *text_col = create_plain_col(card, 3);
    lv_obj_set_flex_grow(text_col, 1);

    device_name_label_ = lv_label_create(text_col);
    lv_label_set_long_mode(device_name_label_, LV_LABEL_LONG_DOT);
    lv_obj_set_width(device_name_label_, LV_PCT(100));
    lv_obj_set_style_text_font(device_name_label_, font_body(), LV_PART_MAIN);
    lv_obj_set_style_text_color(device_name_label_, color(TEXT_PRIMARY_HEX), LV_PART_MAIN);

    device_ver_label_ = lv_label_create(text_col);
    lv_label_set_long_mode(device_ver_label_, LV_LABEL_LONG_DOT);
    lv_obj_set_width(device_ver_label_, LV_PCT(100));
    lv_obj_set_style_text_font(device_ver_label_, font_small(), LV_PART_MAIN);
    lv_obj_set_style_text_color(device_ver_label_, color(TEXT_SECONDARY_HEX), LV_PART_MAIN);

    (void)Widgets::create_pill_badge(
        card, initial.allow_back ? "本地直连" : "配网中", MINT_SOFT_HEX, MINT_HEX);
}

void ConfigPage::build_tab_bar(lv_obj_t *parent)
{
    using namespace Core::Theme;

    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_width(bar, LV_PCT(100));
    lv_obj_set_height(bar, 42);
    lv_obj_set_style_bg_color(bar, color(SURFACE_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(bar, color(BORDER_HEX), LV_PART_MAIN);
    lv_obj_set_style_border_width(bar, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, 14, LV_PART_MAIN);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(bar, false);

    for (size_t i = 0; i < TAB_TITLES.size(); ++i) {
        lv_obj_t *btn = lv_obj_create(bar);
        lv_obj_remove_style_all(btn);
        lv_obj_set_height(btn, LV_PCT(100));
        lv_obj_set_flex_grow(btn, 1);
        lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_clickable(btn, true);
        lv_obj_set_scrollable(btn, false);
        lv_obj_set_user_data(btn, reinterpret_cast<void *>(i));
        lv_obj_add_event_cb(btn, &ConfigPage::on_tab_clicked, LV_EVENT_CLICKED, this);

        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, TAB_TITLES[i]);
        lv_obj_set_style_text_font(lbl, font_body(), LV_PART_MAIN);

        lv_obj_t *ind = lv_obj_create(btn);
        lv_obj_remove_style_all(ind);
        lv_obj_set_size(ind, 34, 3);
        lv_obj_set_style_bg_color(ind, color(PRIMARY_HEX), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(ind, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(ind, 2, LV_PART_MAIN);
        lv_obj_set_style_margin_top(ind, 3, LV_PART_MAIN);

        tab_labels_[i] = lbl;
        tab_indicators_[i] = ind;
    }
}

void ConfigPage::build_network_tab(lv_obj_t *parent, const ConfigState &initial)
{
    using namespace Core::Theme;

    lv_obj_t *panel = create_plain_col(parent, 12);
    tab_panels_[static_cast<size_t>(ConfigTab::Network)] = panel;

    lv_obj_t *wifi_body = Widgets::create_section_card(panel, "Wi-Fi", "无线网络配置", MINT_SOFT_HEX);

    wifi_ssid_ta_ = Widgets::create_labeled_field(wifi_body,
                                                  "Wi-Fi 名称 (SSID)",
                                                  initial.form.wifi_ssid,
                                                  "输入或点击下方选择热点",
                                                  &ConfigPage::on_field_focused,
                                                  this)
                        .textarea;
    bind_field_intent(wifi_ssid_ta_, TextFieldId::WifiSsid, &ConfigPage::on_field_changed, this);

    const auto scan_btn = Widgets::create_quiet_button(wifi_body, "扫描 Wi-Fi 热点");
    scan_btn_ = scan_btn.button;
    scan_btn_label_ = scan_btn.label;
    lv_obj_add_event_cb(scan_btn_, &ConfigPage::on_scan_wifi_clicked, LV_EVENT_CLICKED, this);

    ap_list_container_ = create_plain_col(wifi_body, 6);
    lv_obj_set_hidden(ap_list_container_, true);

    wifi_pass_ta_ = Widgets::create_secret_field(wifi_body,
                                                 "Wi-Fi 密码",
                                                 initial.form.wifi_pass,
                                                 initial.form.wifi_pass_set,
                                                 &ConfigPage::on_field_focused,
                                                 this)
                        .textarea;
    bind_field_intent(wifi_pass_ta_, TextFieldId::WifiPass, &ConfigPage::on_field_changed, this);

    // AI Backend SectionCard
    lv_obj_t *ai_body = Widgets::create_section_card(panel, "AI", "对话后端", LAVENDER_SOFT_HEX);

    lv_obj_t *toggle_box = lv_obj_create(ai_body);
    lv_obj_remove_style_all(toggle_box);
    lv_obj_set_width(toggle_box, LV_PCT(100));
    lv_obj_set_height(toggle_box, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(toggle_box, color(LAVENDER_SOFT_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(toggle_box, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(toggle_box, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_all(toggle_box, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_column(toggle_box, 8, LV_PART_MAIN);
    lv_obj_set_flex_flow(toggle_box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(toggle_box, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(toggle_box, false);

    lv_obj_t *toggle_text = create_plain_col(toggle_box, 2);
    lv_obj_set_flex_grow(toggle_text, 1);

    lv_obj_t *ab_title = lv_label_create(toggle_text);
    lv_label_set_text(ab_title, "使用 AstrBot");
    lv_obj_set_style_text_font(ab_title, font_body(), LV_PART_MAIN);
    lv_obj_set_style_text_color(ab_title, color(TEXT_PRIMARY_HEX), LV_PART_MAIN);

    astrbot_subtitle_ = lv_label_create(toggle_text);
    lv_obj_set_style_text_font(astrbot_subtitle_, font_small(), LV_PART_MAIN);
    lv_obj_set_style_text_color(astrbot_subtitle_, color(TEXT_SECONDARY_HEX), LV_PART_MAIN);

    use_astrbot_sw_ = lv_switch_create(toggle_box);
    apply_switch_style(use_astrbot_sw_);
    lv_obj_add_event_cb(
        use_astrbot_sw_, &ConfigPage::on_astrbot_switch_changed, LV_EVENT_VALUE_CHANGED, this);

    astrbot_fields_ = create_plain_col(ai_body, 10);
    ab_ws_url_ta_ = Widgets::create_labeled_field(astrbot_fields_,
                                                  "AstrBot WebSocket 地址",
                                                  initial.form.ab_ws_url,
                                                  "ws://192.168.1.10:8765",
                                                  &ConfigPage::on_field_focused,
                                                  this)
                        .textarea;
    bind_field_intent(ab_ws_url_ta_, TextFieldId::AbWsUrl, &ConfigPage::on_field_changed, this);

    ab_token_ta_ = Widgets::create_secret_field(astrbot_fields_,
                                                "AstrBot 鉴权 Token",
                                                initial.form.ab_token,
                                                initial.form.ab_token_set,
                                                &ConfigPage::on_field_focused,
                                                this)
                       .textarea;
    bind_field_intent(ab_token_ta_, TextFieldId::AbToken, &ConfigPage::on_field_changed, this);

    llm_fields_ = create_plain_col(ai_body, 10);
    llm_url_ta_ = Widgets::create_labeled_field(llm_fields_,
                                                "LLM Base URL",
                                                initial.form.llm_base_url,
                                                "https://api.deepseek.com",
                                                &ConfigPage::on_field_focused,
                                                this)
                      .textarea;
    bind_field_intent(llm_url_ta_, TextFieldId::LlmUrl, &ConfigPage::on_field_changed, this);

    llm_key_ta_ = Widgets::create_secret_field(llm_fields_,
                                               "LLM API Key",
                                               initial.form.llm_api_key,
                                               initial.form.llm_api_key_set,
                                               &ConfigPage::on_field_focused,
                                               this)
                      .textarea;
    bind_field_intent(llm_key_ta_, TextFieldId::LlmKey, &ConfigPage::on_field_changed, this);

    llm_model_ta_ = Widgets::create_labeled_field(llm_fields_,
                                                  "LLM 模型",
                                                  initial.form.llm_model,
                                                  "deepseek-chat",
                                                  &ConfigPage::on_field_focused,
                                                  this)
                        .textarea;
    bind_field_intent(llm_model_ta_, TextFieldId::LlmModel, &ConfigPage::on_field_changed, this);
}

void ConfigPage::build_voice_tab(lv_obj_t *parent, const ConfigState &initial)
{
    using namespace Core::Theme;

    lv_obj_t *panel = create_plain_col(parent, 12);
    tab_panels_[static_cast<size_t>(ConfigTab::Voice)] = panel;

    lv_obj_t *asr_body = Widgets::create_section_card(panel, "ASR", "语音识别配置", BUTTER_SOFT_HEX);
    stt_url_ta_ = Widgets::create_labeled_field(asr_body,
                                                "ASR Base URL",
                                                initial.form.stt_base_url,
                                                "https://api.xiaomimimo.com/v1",
                                                &ConfigPage::on_field_focused,
                                                this)
                      .textarea;
    bind_field_intent(stt_url_ta_, TextFieldId::SttUrl, &ConfigPage::on_field_changed, this);

    stt_key_ta_ = Widgets::create_secret_field(asr_body,
                                               "ASR API Key",
                                               initial.form.stt_api_key,
                                               initial.form.stt_api_key_set,
                                               &ConfigPage::on_field_focused,
                                               this)
                      .textarea;
    bind_field_intent(stt_key_ta_, TextFieldId::SttKey, &ConfigPage::on_field_changed, this);

    stt_model_ta_ = Widgets::create_labeled_field(asr_body,
                                                  "ASR 模型",
                                                  initial.form.stt_model,
                                                  "mimo-v2.5-asr",
                                                  &ConfigPage::on_field_focused,
                                                  this)
                        .textarea;
    bind_field_intent(stt_model_ta_, TextFieldId::SttModel, &ConfigPage::on_field_changed, this);

    // MiMo TTS SectionCard
    lv_obj_t *tts_body =
        Widgets::create_section_card(panel, "MiMo TTS", "小米 MiMo 语音合成", PRIMARY_SOFT_HEX);

    tts_url_ta_ = Widgets::create_labeled_field(tts_body,
                                                "MiMo Base URL",
                                                initial.form.tts_base_url,
                                                MIMO_DEFAULT_BASE_URL,
                                                &ConfigPage::on_field_focused,
                                                this)
                      .textarea;
    bind_field_intent(tts_url_ta_, TextFieldId::TtsUrl, &ConfigPage::on_field_changed, this);

    tts_key_ta_ = Widgets::create_secret_field(tts_body,
                                               "MiMo API Key",
                                               initial.form.tts_api_key,
                                               initial.form.tts_api_key_set,
                                               &ConfigPage::on_field_focused,
                                               this)
                      .textarea;
    bind_field_intent(tts_key_ta_, TextFieldId::TtsKey, &ConfigPage::on_field_changed, this);

    lv_obj_t *model_col = create_plain_col(tts_body, 6);
    lv_obj_t *model_lbl = lv_label_create(model_col);
    lv_label_set_text(model_lbl, "MiMo 模型");
    lv_obj_set_style_text_font(model_lbl, font_small(), LV_PART_MAIN);
    lv_obj_set_style_text_color(model_lbl, color(TEXT_SECONDARY_HEX), LV_PART_MAIN);

    lv_obj_t *model_flow = lv_obj_create(model_col);
    lv_obj_remove_style_all(model_flow);
    lv_obj_set_width(model_flow, LV_PCT(100));
    lv_obj_set_height(model_flow, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(model_flow, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(model_flow, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_column(model_flow, 6, LV_PART_MAIN);
    lv_obj_set_scrollable(model_flow, false);

    constexpr std::array<const char *, 2> MODEL_CHIP_TEXTS = {
        "音色设计 · voicedesign",
        "预置音色 · mimo-v2.5-tts",
    };
    for (size_t i = 0; i < MODEL_CHIP_TEXTS.size(); ++i) {
        lv_obj_t *chip = lv_button_create(model_flow);
        lv_obj_set_user_data(chip, reinterpret_cast<void *>(i));
        lv_obj_add_event_cb(chip, &ConfigPage::on_tts_model_chip_clicked, LV_EVENT_CLICKED, this);
        lv_obj_t *lbl = lv_label_create(chip);
        lv_label_set_text(lbl, MODEL_CHIP_TEXTS[i]);
        tts_model_chip_btns_[i] = chip;
        tts_model_chip_labels_[i] = lbl;
    }

    tts_vd_panel_ = create_plain_col(tts_body, 10);
    tts_vd_prompt_ta_ = Widgets::create_labeled_field(tts_vd_panel_,
                                                      "音色设计提示词 (messages[user])",
                                                      initial.form.tts_voice_prompt,
                                                      "描述年龄、声线、语速与情绪，留空用米诺默认",
                                                      &ConfigPage::on_field_focused,
                                                      this)
                            .textarea;
    bind_field_intent(tts_vd_prompt_ta_, TextFieldId::TtsPrompt, &ConfigPage::on_field_changed, this);

    lv_obj_t *opt_box = lv_obj_create(tts_vd_panel_);
    lv_obj_remove_style_all(opt_box);
    lv_obj_set_width(opt_box, LV_PCT(100));
    lv_obj_set_height(opt_box, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(opt_box, color(PRIMARY_SOFT_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(opt_box, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(opt_box, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_all(opt_box, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_column(opt_box, 8, LV_PART_MAIN);
    lv_obj_set_flex_flow(opt_box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(opt_box, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(opt_box, false);

    lv_obj_t *opt_text = create_plain_col(opt_box, 2);
    lv_obj_set_flex_grow(opt_text, 1);

    lv_obj_t *opt_title = lv_label_create(opt_text);
    lv_label_set_text(opt_title, "智能文本润色");
    lv_obj_set_style_text_font(opt_title, font_body(), LV_PART_MAIN);
    lv_obj_set_style_text_color(opt_title, color(TEXT_PRIMARY_HEX), LV_PART_MAIN);

    lv_obj_t *opt_sub = lv_label_create(opt_text);
    lv_label_set_text(opt_sub, "开启 audio.optimize_text_preview（仅 voicedesign 支持）");
    lv_label_set_long_mode(opt_sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(opt_sub, LV_PCT(100));
    lv_obj_set_style_text_font(opt_sub, font_small(), LV_PART_MAIN);
    lv_obj_set_style_text_color(opt_sub, color(TEXT_SECONDARY_HEX), LV_PART_MAIN);

    tts_optimize_sw_ = lv_switch_create(opt_box);
    apply_switch_style(tts_optimize_sw_);
    lv_obj_add_event_cb(tts_optimize_sw_,
                        &ConfigPage::on_tts_optimize_switch_changed,
                        LV_EVENT_VALUE_CHANGED,
                        this);

    tts_preset_panel_ = create_plain_col(tts_body, 10);
    lv_obj_t *preset_lbl = lv_label_create(tts_preset_panel_);
    lv_label_set_text(preset_lbl, "预置音色 (audio.voice)");
    lv_obj_set_style_text_font(preset_lbl, font_small(), LV_PART_MAIN);
    lv_obj_set_style_text_color(preset_lbl, color(TEXT_SECONDARY_HEX), LV_PART_MAIN);

    lv_obj_t *preset_flow = lv_obj_create(tts_preset_panel_);
    lv_obj_remove_style_all(preset_flow);
    lv_obj_set_width(preset_flow, LV_PCT(100));
    lv_obj_set_height(preset_flow, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(preset_flow, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(preset_flow, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_column(preset_flow, 6, LV_PART_MAIN);
    lv_obj_set_scrollable(preset_flow, false);

    for (size_t i = 0; i < MIMO_PRESET_VOICES.size(); ++i) {
        lv_obj_t *chip = lv_button_create(preset_flow);
        lv_obj_set_user_data(chip, reinterpret_cast<void *>(i));
        lv_obj_add_event_cb(chip, &ConfigPage::on_preset_voice_chip_clicked, LV_EVENT_CLICKED, this);
        lv_obj_t *lbl = lv_label_create(chip);
        lv_label_set_text(lbl, MIMO_PRESET_VOICES[i].label);
        preset_chip_btns_[i] = chip;
        preset_chip_labels_[i] = lbl;
    }

    tts_preset_prompt_ta_ = Widgets::create_labeled_field(
                                tts_preset_panel_,
                                "风格 / 语气提示词（可选，messages[user]）",
                                initial.form.tts_voice_prompt,
                                "例如：用温柔、轻快且带一点笑意的语气朗读",
                                &ConfigPage::on_field_focused,
                                this)
                                .textarea;
    bind_field_intent(
        tts_preset_prompt_ta_, TextFieldId::TtsPrompt, &ConfigPage::on_field_changed, this);

    lv_obj_t *badges_row = lv_obj_create(tts_body);
    lv_obj_remove_style_all(badges_row);
    lv_obj_set_width(badges_row, LV_PCT(100));
    lv_obj_set_height(badges_row, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(badges_row, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(badges_row, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_row(badges_row, 6, LV_PART_MAIN);
    lv_obj_set_scrollable(badges_row, false);

    (void)Widgets::create_pill_badge(badges_row, "stream: true", MINT_SOFT_HEX, MINT_HEX);
    (void)Widgets::create_pill_badge(
        badges_row, "format: pcm16 · 24kHz", BUTTER_SOFT_HEX, TEXT_PRIMARY_HEX);
}

void ConfigPage::build_audio_tab(lv_obj_t *parent)
{
    using namespace Core::Theme;

    lv_obj_t *panel = create_plain_col(parent, 12);
    tab_panels_[static_cast<size_t>(ConfigTab::Audio)] = panel;

    lv_obj_t *vol_body = Widgets::create_section_card(panel, "音量", "扬声器与增益", PRIMARY_SOFT_HEX);

    lv_obj_t *vol_row = create_plain_row(vol_body, 8);
    lv_obj_t *vol_lbl = lv_label_create(vol_row);
    lv_label_set_text(vol_lbl, "初始音量");
    lv_obj_set_style_text_font(vol_lbl, font_body(), LV_PART_MAIN);
    lv_obj_set_style_text_color(vol_lbl, color(TEXT_PRIMARY_HEX), LV_PART_MAIN);
    volume_badge_ = Widgets::create_pill_badge(vol_row, "100%", PRIMARY_SOFT_HEX, PRIMARY_HEX);

    volume_slider_ = lv_slider_create(vol_body);
    lv_obj_set_width(volume_slider_, LV_PCT(100));
    lv_slider_set_range(volume_slider_, 0, 100);
    apply_slider_style(volume_slider_);
    lv_obj_add_event_cb(
        volume_slider_, &ConfigPage::on_volume_slider_changed, LV_EVENT_VALUE_CHANGED, this);

    (void)Widgets::create_divider(vol_body);

    lv_obj_t *gain_row = create_plain_row(vol_body, 8);
    lv_obj_t *gain_lbl = lv_label_create(gain_row);
    lv_label_set_text(gain_lbl, "软件增益");
    lv_obj_set_style_text_font(gain_lbl, font_body(), LV_PART_MAIN);
    lv_obj_set_style_text_color(gain_lbl, color(TEXT_PRIMARY_HEX), LV_PART_MAIN);
    gain_badge_ = Widgets::create_pill_badge(gain_row, "1.8x", BUTTER_SOFT_HEX, TEXT_PRIMARY_HEX);

    gain_slider_ = lv_slider_create(vol_body);
    lv_obj_set_width(gain_slider_, LV_PCT(100));
    lv_slider_set_range(gain_slider_, 5, 30);
    apply_slider_style(gain_slider_);
    lv_obj_add_event_cb(
        gain_slider_, &ConfigPage::on_gain_slider_changed, LV_EVENT_VALUE_CHANGED, this);

    lv_obj_t *reset_body = Widgets::create_section_card(panel, "重置", "设备维护", DANGER_SOFT_HEX);
    lv_obj_t *reset_desc = lv_label_create(reset_body);
    lv_label_set_text(reset_desc,
                      "清空用户网络与接口配置（保留出厂信息），重置后需重新配置。");
    lv_label_set_long_mode(reset_desc, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(reset_desc, LV_PCT(100));
    lv_obj_set_style_text_font(reset_desc, font_small(), LV_PART_MAIN);
    lv_obj_set_style_text_color(reset_desc, color(TEXT_SECONDARY_HEX), LV_PART_MAIN);

    const auto reset_btn = Widgets::create_danger_button(reset_body, "重置用户配置");
    reset_btn_ = reset_btn.button;
    reset_btn_label_ = reset_btn.label;
    lv_obj_add_event_cb(reset_btn_, &ConfigPage::on_reset_clicked, LV_EVENT_CLICKED, this);
}

void ConfigPage::build_action_dock(lv_obj_t *parent)
{
    action_dock_ = Widgets::create_action_dock(parent);
    banner_.create(action_dock_);

    reboot_cb_ = lv_checkbox_create(action_dock_);
    lv_checkbox_set_text(reboot_cb_, "保存后重启米诺");
    Core::Theme::apply_checkbox_style(reboot_cb_);
    lv_obj_add_event_cb(
        reboot_cb_, &ConfigPage::on_reboot_cb_changed, LV_EVENT_VALUE_CHANGED, this);

    const auto save_btn = Widgets::create_primary_button(action_dock_, "保存到米诺");
    lv_obj_add_event_cb(save_btn.button, &ConfigPage::on_save_clicked, LV_EVENT_CLICKED, this);
}

void ConfigPage::build_keyboard(lv_obj_t *parent)
{
    using namespace Core::Theme;

    keyboard_ = lv_keyboard_create(parent);
    lv_obj_set_width(keyboard_, LV_PCT(100));
    lv_obj_set_height(keyboard_, 205);
    lv_obj_set_style_bg_color(keyboard_, color(SURFACE_WARM_HEX), LV_PART_MAIN);
    lv_obj_set_style_bg_color(keyboard_, color(SURFACE_HEX), LV_PART_ITEMS);
    lv_obj_set_style_text_color(keyboard_, color(TEXT_PRIMARY_HEX), LV_PART_ITEMS);
    lv_obj_set_style_border_color(keyboard_, color(BORDER_HEX), LV_PART_ITEMS);
    lv_obj_set_style_border_width(keyboard_, 1, LV_PART_ITEMS);
    lv_obj_set_style_radius(keyboard_, 6, LV_PART_ITEMS);
    lv_obj_set_hidden(keyboard_, true);
    lv_obj_add_event_cb(keyboard_, &ConfigPage::on_keyboard_event, LV_EVENT_READY, this);
    lv_obj_add_event_cb(keyboard_, &ConfigPage::on_keyboard_event, LV_EVENT_CANCEL, this);
}

void ConfigPage::render(const ConfigState &state)
{
    rendering_ = true;

    // Device info card
    const std::string dev_name = state.info.device_id.empty() ? "Milo 米诺" : state.info.device_id;
    sync_label_text(device_name_label_, dev_name);
    const std::string ver_str =
        "固件 " + (state.info.fw.empty() ? std::string{"-"} : state.info.fw) + " · 硬件 " +
        (state.info.hw_rev.empty() ? std::string{"-"} : state.info.hw_rev);
    sync_label_text(device_ver_label_, ver_str);

    // Tabs
    render_tabs(state.active_tab);

    // Network tab
    sync_textarea(wifi_ssid_ta_, state.form.wifi_ssid);
    sync_textarea(wifi_pass_ta_, state.form.wifi_pass);
    sync_disabled(scan_btn_, state.scanning_wifi);
    sync_label_text(scan_btn_label_, state.scanning_wifi ? "正在扫描热点…" : "扫描 Wi-Fi 热点");
    render_scanned_aps(state);

    sync_checked(use_astrbot_sw_, state.form.use_astrbot);
    sync_label_text(astrbot_subtitle_,
                    state.form.use_astrbot ? "通过 WebSocket 接入 AstrBot" : "直连 OpenAI 兼容模型");
    sync_hidden(astrbot_fields_, !state.form.use_astrbot);
    sync_hidden(llm_fields_, state.form.use_astrbot);
    sync_textarea(ab_ws_url_ta_, state.form.ab_ws_url);
    sync_textarea(ab_token_ta_, state.form.ab_token);
    sync_textarea(llm_url_ta_, state.form.llm_base_url);
    sync_textarea(llm_key_ta_, state.form.llm_api_key);
    sync_textarea(llm_model_ta_, state.form.llm_model);

    // Voice tab
    sync_textarea(stt_url_ta_, state.form.stt_base_url);
    sync_textarea(stt_key_ta_, state.form.stt_api_key);
    sync_textarea(stt_model_ta_, state.form.stt_model);

    sync_textarea(tts_url_ta_, state.form.tts_base_url);
    sync_textarea(tts_key_ta_, state.form.tts_api_key);
    const bool vd = is_mimo_voice_design(state.form.tts_model);
    if (!rendered_tts_vd_ || *rendered_tts_vd_ != vd) {
        rendered_tts_vd_ = vd;
        Core::Theme::apply_chip_style(tts_model_chip_btns_[0], tts_model_chip_labels_[0], vd);
        Core::Theme::apply_chip_style(tts_model_chip_btns_[1], tts_model_chip_labels_[1], !vd);
    }
    sync_hidden(tts_vd_panel_, !vd);
    sync_hidden(tts_preset_panel_, vd);
    sync_textarea(tts_vd_prompt_ta_, state.form.tts_voice_prompt);
    sync_textarea(tts_preset_prompt_ta_, state.form.tts_voice_prompt);
    sync_checked(tts_optimize_sw_, state.form.tts_optimize_text_preview);
    if (!tts_voice_initialized_ || rendered_tts_voice_ != state.form.tts_voice) {
        tts_voice_initialized_ = true;
        rendered_tts_voice_ = state.form.tts_voice;
        for (size_t i = 0; i < MIMO_PRESET_VOICES.size(); ++i) {
            const bool selected = (state.form.tts_voice == MIMO_PRESET_VOICES[i].id);
            Core::Theme::apply_chip_style(preset_chip_btns_[i], preset_chip_labels_[i], selected);
        }
    }

    // Audio tab
    if (lv_slider_get_value(volume_slider_) != state.form.spk_volume) {
        lv_slider_set_value(volume_slider_, state.form.spk_volume, LV_ANIM_OFF);
    }
    std::array<char, 16> vol_buf{};
    std::snprintf(vol_buf.data(), vol_buf.size(), "%d%%", state.form.spk_volume);
    sync_label_text(volume_badge_, vol_buf.data());

    const int gain_tenths =
        std::clamp(static_cast<int>(std::lround(state.form.spk_gain * 10.0f)), 5, 30);
    if (lv_slider_get_value(gain_slider_) != gain_tenths) {
        lv_slider_set_value(gain_slider_, gain_tenths, LV_ANIM_OFF);
    }
    std::array<char, 16> gain_buf{};
    std::snprintf(gain_buf.data(), gain_buf.size(), "%d.%dx", gain_tenths / 10, gain_tenths % 10);
    sync_label_text(gain_badge_, gain_buf.data());

    sync_disabled(reset_btn_, state.resetting);
    sync_label_text(reset_btn_label_, state.resetting ? "正在重置…" : "重置用户配置");

    // Action dock
    sync_checked(reboot_cb_, state.reboot_after_save);
    if (!rendered_banner_err_ || *rendered_banner_err_ != state.banner_is_error ||
        rendered_banner_msg_ != state.banner_message) {
        rendered_banner_err_ = state.banner_is_error;
        rendered_banner_msg_ = state.banner_message;
        if (state.banner_message.empty()) {
            banner_.hide();
        } else {
            banner_.show(state.banner_message, state.banner_is_error);
        }
    }

    // Modal dialog
    render_reset_dialog(state.show_reset_dialog);

    rendering_ = false;
}

void ConfigPage::render_tabs(ConfigTab active_tab)
{
    using namespace Core::Theme;
    if (tab_initialized_ && rendered_tab_ == active_tab) {
        return;
    }
    tab_initialized_ = true;
    rendered_tab_ = active_tab;

    for (size_t i = 0; i < tab_panels_.size(); ++i) {
        const bool selected = (i == static_cast<size_t>(active_tab));
        lv_obj_set_style_text_color(
            tab_labels_[i],
            color(selected ? PRIMARY_HEX : TEXT_SECONDARY_HEX),
            LV_PART_MAIN);
        lv_obj_set_hidden(tab_indicators_[i], !selected);
        lv_obj_set_hidden(tab_panels_[i], !selected);
    }
    lv_obj_scroll_to_y(body_, 0, LV_ANIM_OFF);
}

void ConfigPage::render_scanned_aps(const ConfigState &state)
{
    using namespace Core::Theme;
    if (rendered_ap_version_ == state.ap_list_version) {
        return;
    }
    rendered_ap_version_ = state.ap_list_version;

    lv_obj_clean(ap_list_container_);
    if (state.scanned_aps.empty()) {
        lv_obj_set_hidden(ap_list_container_, true);
        return;
    }

    lv_obj_set_hidden(ap_list_container_, false);
    for (size_t i = 0; i < state.scanned_aps.size(); ++i) {
        const auto &ap = state.scanned_aps[i];
        lv_obj_t *row = lv_obj_create(ap_list_container_);
        lv_obj_remove_style_all(row);
        lv_obj_set_width(row, LV_PCT(100));
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(row, color(SURFACE_WARM_HEX), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(
            row, color(PRIMARY_SOFT_HEX), sel(LV_PART_MAIN, LV_STATE_PRESSED));
        lv_obj_set_style_border_color(row, color(BORDER_HEX), LV_PART_MAIN);
        lv_obj_set_style_border_width(row, 1, LV_PART_MAIN);
        lv_obj_set_style_radius(row, 10, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(row, 10, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(row, 8, LV_PART_MAIN);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(
            row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_clickable(row, true);
        lv_obj_set_scrollable(row, false);
        lv_obj_set_user_data(row, reinterpret_cast<void *>(i));
        lv_obj_add_event_cb(row, &ConfigPage::on_ap_row_clicked, LV_EVENT_CLICKED, this);

        lv_obj_t *ssid_lbl = lv_label_create(row);
        lv_label_set_text(ssid_lbl, ap.ssid.c_str());
        lv_label_set_long_mode(ssid_lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_flex_grow(ssid_lbl, 1);
        lv_obj_set_style_text_font(ssid_lbl, font_small(), LV_PART_MAIN);
        lv_obj_set_style_text_color(ssid_lbl, color(TEXT_PRIMARY_HEX), LV_PART_MAIN);

        lv_obj_t *rssi_lbl = lv_label_create(row);
        std::array<char, 20> rssi_buf{};
        std::snprintf(rssi_buf.data(), rssi_buf.size(), "%d dBm", ap.rssi);
        lv_label_set_text(rssi_lbl, rssi_buf.data());
        lv_obj_set_style_text_font(rssi_lbl, font_small(), LV_PART_MAIN);
        lv_obj_set_style_text_color(
            rssi_lbl, color(ap.rssi < -75 ? TEXT_SECONDARY_HEX : MINT_HEX), LV_PART_MAIN);
    }
}

void ConfigPage::render_reset_dialog(bool visible)
{
    using namespace Core::Theme;

    if (!visible) {
        if (reset_modal_ != nullptr) {
            lv_obj_delete(reset_modal_);
            reset_modal_ = nullptr;
        }
        return;
    }
    if (reset_modal_ != nullptr) {
        return;
    }

    hide_keyboard();
    reset_modal_ = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(reset_modal_);
    lv_obj_set_size(reset_modal_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(reset_modal_, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(reset_modal_, LV_OPA_50, LV_PART_MAIN);
    lv_obj_set_flex_flow(reset_modal_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(reset_modal_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(reset_modal_, 20, LV_PART_MAIN);

    lv_obj_t *card = lv_obj_create(reset_modal_);
    lv_obj_remove_style_all(card);
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    apply_card_surface(card, CARD_RADIUS);
    lv_obj_set_style_pad_all(card, 16, LV_PART_MAIN);
    lv_obj_set_style_pad_row(card, 12, LV_PART_MAIN);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scrollable(card, false);

    lv_obj_t *title = lv_label_create(card);
    lv_label_set_text(title, "确认重置用户配置？");
    lv_obj_set_style_text_font(title, font_title(), LV_PART_MAIN);
    lv_obj_set_style_text_color(title, color(TEXT_PRIMARY_HEX), LV_PART_MAIN);

    lv_obj_t *msg = lv_label_create(card);
    lv_label_set_text(msg, "将清空 Wi-Fi 与全部语音/模型配置（保留出厂信息），是否继续？");
    lv_label_set_long_mode(msg, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(msg, LV_PCT(100));
    lv_obj_set_style_text_font(msg, font_small(), LV_PART_MAIN);
    lv_obj_set_style_text_color(msg, color(TEXT_SECONDARY_HEX), LV_PART_MAIN);

    lv_obj_t *btn_row = create_plain_row(card, 10);
    const auto cancel_btn = Widgets::create_quiet_button(btn_row, "取消");
    lv_obj_set_flex_grow(cancel_btn.button, 1);
    lv_obj_add_event_cb(
        cancel_btn.button, &ConfigPage::on_reset_cancel_clicked, LV_EVENT_CLICKED, this);

    const auto confirm_btn = Widgets::create_danger_button(btn_row, "确认重置");
    lv_obj_set_flex_grow(confirm_btn.button, 1);
    lv_obj_add_event_cb(
        confirm_btn.button, &ConfigPage::on_reset_confirm_clicked, LV_EVENT_CLICKED, this);
}

void ConfigPage::show_keyboard_for(lv_obj_t *ta)
{
    if (keyboard_ == nullptr || ta == nullptr) {
        return;
    }
    lv_keyboard_set_textarea(keyboard_, ta);
    lv_obj_set_hidden(action_dock_, true);
    lv_obj_set_hidden(keyboard_, false);
    lv_obj_update_layout(root_);
    lv_obj_scroll_to_view_recursive(ta, LV_ANIM_ON);
}

void ConfigPage::hide_keyboard()
{
    if (keyboard_ == nullptr) {
        return;
    }
    lv_keyboard_set_textarea(keyboard_, nullptr);
    lv_obj_set_hidden(keyboard_, true);
    lv_obj_set_hidden(action_dock_, false);
}

void ConfigPage::on_back_clicked(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    if (self != nullptr && self->view_model_ != nullptr) {
        self->hide_keyboard();
        self->view_model_->dispatch(ConfigIntent{BackClicked{}});
    }
}

void ConfigPage::on_field_focused(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    auto *ta = static_cast<lv_obj_t *>(lv_event_get_target(e));
    if (self != nullptr) {
        self->show_keyboard_for(ta);
    }
}

void ConfigPage::on_field_changed(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    auto *ta = static_cast<lv_obj_t *>(lv_event_get_target(e));
    if (self == nullptr || self->rendering_ || self->view_model_ == nullptr || ta == nullptr) {
        return;
    }
    const char *raw = lv_textarea_get_text(ta);
    std::string val = (raw != nullptr) ? std::string{raw} : std::string{};
    const auto id = static_cast<TextFieldId>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(ta)));
    switch (id) {
    case TextFieldId::WifiSsid:
        self->view_model_->dispatch(ConfigIntent{UpdateWifiSsid{std::move(val)}});
        break;
    case TextFieldId::WifiPass:
        self->view_model_->dispatch(ConfigIntent{UpdateWifiPass{std::move(val)}});
        break;
    case TextFieldId::AbWsUrl:
        self->view_model_->dispatch(ConfigIntent{UpdateAbWsUrl{std::move(val)}});
        break;
    case TextFieldId::AbToken:
        self->view_model_->dispatch(ConfigIntent{UpdateAbToken{std::move(val)}});
        break;
    case TextFieldId::LlmUrl:
        self->view_model_->dispatch(ConfigIntent{UpdateLlmUrl{std::move(val)}});
        break;
    case TextFieldId::LlmKey:
        self->view_model_->dispatch(ConfigIntent{UpdateLlmKey{std::move(val)}});
        break;
    case TextFieldId::LlmModel:
        self->view_model_->dispatch(ConfigIntent{UpdateLlmModel{std::move(val)}});
        break;
    case TextFieldId::SttUrl:
        self->view_model_->dispatch(ConfigIntent{UpdateSttUrl{std::move(val)}});
        break;
    case TextFieldId::SttKey:
        self->view_model_->dispatch(ConfigIntent{UpdateSttKey{std::move(val)}});
        break;
    case TextFieldId::SttModel:
        self->view_model_->dispatch(ConfigIntent{UpdateSttModel{std::move(val)}});
        break;
    case TextFieldId::TtsUrl:
        self->view_model_->dispatch(ConfigIntent{UpdateTtsUrl{std::move(val)}});
        break;
    case TextFieldId::TtsKey:
        self->view_model_->dispatch(ConfigIntent{UpdateTtsKey{std::move(val)}});
        break;
    case TextFieldId::TtsPrompt:
        self->view_model_->dispatch(ConfigIntent{UpdateTtsVoicePrompt{std::move(val)}});
        break;
    }
}

void ConfigPage::on_keyboard_event(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    if (self != nullptr) {
        self->hide_keyboard();
    }
}

void ConfigPage::on_tab_clicked(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    auto *btn = static_cast<lv_obj_t *>(lv_event_get_target(e));
    if (self != nullptr && self->view_model_ != nullptr && btn != nullptr) {
        self->hide_keyboard();
        const auto idx = reinterpret_cast<uintptr_t>(lv_obj_get_user_data(btn));
        self->view_model_->dispatch(ConfigIntent{SelectTab{static_cast<ConfigTab>(idx)}});
    }
}

void ConfigPage::on_scan_wifi_clicked(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    if (self != nullptr && self->view_model_ != nullptr) {
        self->hide_keyboard();
        self->view_model_->dispatch(ConfigIntent{StartWifiScan{}});
    }
}

void ConfigPage::on_ap_row_clicked(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    auto *row = static_cast<lv_obj_t *>(lv_event_get_target(e));
    if (self != nullptr && self->view_model_ != nullptr && row != nullptr) {
        const auto idx = static_cast<size_t>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(row)));
        self->view_model_->dispatch(ConfigIntent{SelectScannedAp{idx}});
    }
}

void ConfigPage::on_astrbot_switch_changed(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    if (self != nullptr && !self->rendering_ && self->view_model_ != nullptr) {
        const bool checked = lv_obj_has_state(self->use_astrbot_sw_, LV_STATE_CHECKED);
        self->view_model_->dispatch(ConfigIntent{ToggleAstrbot{checked}});
    }
}

void ConfigPage::on_tts_model_chip_clicked(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    auto *btn = static_cast<lv_obj_t *>(lv_event_get_target(e));
    if (self != nullptr && self->view_model_ != nullptr && btn != nullptr) {
        const auto idx = reinterpret_cast<uintptr_t>(lv_obj_get_user_data(btn));
        const std::string model = (idx == 0) ? std::string{MIMO_MODEL_VOICE_DESIGN}
                                             : std::string{MIMO_MODEL_PRESET};
        self->view_model_->dispatch(ConfigIntent{SelectTtsModel{model}});
    }
}

void ConfigPage::on_tts_optimize_switch_changed(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    if (self != nullptr && !self->rendering_ && self->view_model_ != nullptr) {
        const bool checked = lv_obj_has_state(self->tts_optimize_sw_, LV_STATE_CHECKED);
        self->view_model_->dispatch(ConfigIntent{ToggleTtsOptimize{checked}});
    }
}

void ConfigPage::on_preset_voice_chip_clicked(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    auto *btn = static_cast<lv_obj_t *>(lv_event_get_target(e));
    if (self != nullptr && self->view_model_ != nullptr && btn != nullptr) {
        const auto idx = static_cast<size_t>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(btn)));
        if (idx < MIMO_PRESET_VOICES.size()) {
            self->view_model_->dispatch(ConfigIntent{SelectTtsPresetVoice{MIMO_PRESET_VOICES[idx].id}});
        }
    }
}

void ConfigPage::on_volume_slider_changed(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    if (self != nullptr && !self->rendering_ && self->view_model_ != nullptr) {
        const int val = static_cast<int>(lv_slider_get_value(self->volume_slider_));
        self->view_model_->dispatch(ConfigIntent{UpdateSpkVolume{val}});
    }
}

void ConfigPage::on_gain_slider_changed(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    if (self != nullptr && !self->rendering_ && self->view_model_ != nullptr) {
        const int tenths = static_cast<int>(lv_slider_get_value(self->gain_slider_));
        self->view_model_->dispatch(ConfigIntent{UpdateSpkGainTenths{tenths}});
    }
}

void ConfigPage::on_reboot_cb_changed(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    if (self != nullptr && !self->rendering_ && self->view_model_ != nullptr) {
        const bool checked = lv_obj_has_state(self->reboot_cb_, LV_STATE_CHECKED);
        self->view_model_->dispatch(ConfigIntent{ToggleRebootAfterSave{checked}});
    }
}

void ConfigPage::on_reset_clicked(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    if (self != nullptr && self->view_model_ != nullptr) {
        self->view_model_->dispatch(ConfigIntent{OpenResetDialog{}});
    }
}

void ConfigPage::on_reset_confirm_clicked(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    if (self != nullptr && self->view_model_ != nullptr) {
        self->view_model_->dispatch(ConfigIntent{ConfirmReset{}});
    }
}

void ConfigPage::on_reset_cancel_clicked(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    if (self != nullptr && self->view_model_ != nullptr) {
        self->view_model_->dispatch(ConfigIntent{CancelResetDialog{}});
    }
}

void ConfigPage::on_save_clicked(lv_event_t *e)
{
    auto *self = static_cast<ConfigPage *>(lv_event_get_user_data(e));
    if (self != nullptr && self->view_model_ != nullptr) {
        self->hide_keyboard();
        self->view_model_->dispatch(ConfigIntent{SaveClicked{}});
    }
}

void ConfigPage::on_scan_poll_timer(lv_timer_t *timer)
{
    auto *self = static_cast<ConfigPage *>(lv_timer_get_user_data(timer));
    if (self != nullptr && self->view_model_ != nullptr) {
        self->view_model_->dispatch(ConfigIntent{PollWifiScan{}});
    }
}

} // namespace UI::Features::Config
