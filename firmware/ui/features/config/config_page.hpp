#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>

#include "lvgl.h"

#include "features/config/config_contract.hpp"
#include "features/config/config_view_model.hpp"
#include "widgets/status_banner.hpp"

namespace UI::Features::Config {

/**
 * @brief Pure LVGL View for Config screen (MVVM + UDF).
 *
 * Holds zero business logic: forwards all user interactions as ConfigIntent to ConfigViewModel,
 * and purely renders immutable ConfigState snapshots.
 */
class ConfigPage {
public:
    ConfigPage() noexcept = default;
    ~ConfigPage();

    ConfigPage(const ConfigPage &) = delete;
    ConfigPage &operator=(const ConfigPage &) = delete;

    void build(lv_obj_t *parent, ConfigViewModel &view_model);
    void render(const ConfigState &state);

private:
    void build_header(lv_obj_t *parent, const ConfigState &initial);
    void build_device_card(lv_obj_t *parent, const ConfigState &initial);
    void build_tab_bar(lv_obj_t *parent);
    void build_network_tab(lv_obj_t *parent, const ConfigState &initial);
    void build_voice_tab(lv_obj_t *parent, const ConfigState &initial);
    void build_audio_tab(lv_obj_t *parent);
    void build_action_dock(lv_obj_t *parent);
    void build_keyboard(lv_obj_t *parent);

    void render_tabs(ConfigTab active_tab);
    void render_scanned_aps(const ConfigState &state);
    void render_reset_dialog(bool visible);

    void show_keyboard_for(lv_obj_t *ta);
    void hide_keyboard();

    static void on_back_clicked(lv_event_t *e);
    static void on_field_focused(lv_event_t *e);
    static void on_field_changed(lv_event_t *e);
    static void on_keyboard_event(lv_event_t *e);
    static void on_tab_clicked(lv_event_t *e);
    static void on_scan_wifi_clicked(lv_event_t *e);
    static void on_ap_row_clicked(lv_event_t *e);
    static void on_astrbot_switch_changed(lv_event_t *e);
    static void on_tts_model_chip_clicked(lv_event_t *e);
    static void on_tts_optimize_switch_changed(lv_event_t *e);
    static void on_preset_voice_chip_clicked(lv_event_t *e);
    static void on_volume_slider_changed(lv_event_t *e);
    static void on_gain_slider_changed(lv_event_t *e);
    static void on_reboot_cb_changed(lv_event_t *e);
    static void on_reset_clicked(lv_event_t *e);
    static void on_reset_confirm_clicked(lv_event_t *e);
    static void on_reset_cancel_clicked(lv_event_t *e);
    static void on_save_clicked(lv_event_t *e);
    static void on_scan_poll_timer(lv_timer_t *timer);

    ConfigViewModel *view_model_ = nullptr;
    bool rendering_ = false;
    ConfigTab rendered_tab_ = ConfigTab::Network;
    bool tab_initialized_ = false;
    uint32_t rendered_ap_version_ = UINT32_MAX;
    std::optional<bool> rendered_tts_vd_{};
    std::string rendered_tts_voice_{};
    bool tts_voice_initialized_ = false;
    std::string rendered_banner_msg_{};
    std::optional<bool> rendered_banner_err_{};

    lv_obj_t *root_ = nullptr;
    lv_obj_t *body_ = nullptr;
    lv_obj_t *action_dock_ = nullptr;
    lv_obj_t *keyboard_ = nullptr;
    lv_obj_t *reset_modal_ = nullptr;
    lv_timer_t *scan_poll_timer_ = nullptr;

    // Header & device card
    lv_obj_t *device_name_label_ = nullptr;
    lv_obj_t *device_ver_label_ = nullptr;

    // Tab bar
    std::array<lv_obj_t *, 3> tab_labels_{};
    std::array<lv_obj_t *, 3> tab_indicators_{};
    std::array<lv_obj_t *, 3> tab_panels_{};

    // Network tab
    lv_obj_t *wifi_ssid_ta_ = nullptr;
    lv_obj_t *wifi_pass_ta_ = nullptr;
    lv_obj_t *scan_btn_ = nullptr;
    lv_obj_t *scan_btn_label_ = nullptr;
    lv_obj_t *ap_list_container_ = nullptr;

    lv_obj_t *use_astrbot_sw_ = nullptr;
    lv_obj_t *astrbot_subtitle_ = nullptr;
    lv_obj_t *astrbot_fields_ = nullptr;
    lv_obj_t *llm_fields_ = nullptr;
    lv_obj_t *ab_ws_url_ta_ = nullptr;
    lv_obj_t *ab_token_ta_ = nullptr;
    lv_obj_t *llm_url_ta_ = nullptr;
    lv_obj_t *llm_key_ta_ = nullptr;
    lv_obj_t *llm_model_ta_ = nullptr;

    // Voice tab
    lv_obj_t *stt_url_ta_ = nullptr;
    lv_obj_t *stt_key_ta_ = nullptr;
    lv_obj_t *stt_model_ta_ = nullptr;

    lv_obj_t *tts_url_ta_ = nullptr;
    lv_obj_t *tts_key_ta_ = nullptr;
    std::array<lv_obj_t *, 2> tts_model_chip_btns_{};
    std::array<lv_obj_t *, 2> tts_model_chip_labels_{};
    lv_obj_t *tts_vd_panel_ = nullptr;
    lv_obj_t *tts_preset_panel_ = nullptr;
    lv_obj_t *tts_vd_prompt_ta_ = nullptr;
    lv_obj_t *tts_optimize_sw_ = nullptr;
    lv_obj_t *tts_preset_prompt_ta_ = nullptr;
    std::array<lv_obj_t *, 9> preset_chip_btns_{};
    std::array<lv_obj_t *, 9> preset_chip_labels_{};

    // Audio tab
    lv_obj_t *volume_slider_ = nullptr;
    lv_obj_t *volume_badge_ = nullptr;
    lv_obj_t *gain_slider_ = nullptr;
    lv_obj_t *gain_badge_ = nullptr;
    lv_obj_t *reset_btn_ = nullptr;
    lv_obj_t *reset_btn_label_ = nullptr;

    // Action dock
    Widgets::StatusBanner banner_;
    lv_obj_t *reboot_cb_ = nullptr;
};

} // namespace UI::Features::Config
