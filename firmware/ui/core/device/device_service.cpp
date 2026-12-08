#include "core/device/device_service.hpp"

#include <algorithm>
#include <memory>
#include <unordered_map>

#include "cJSON.h"
#include "config_store.hpp"
#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace UI::Core::Device {

namespace {

constexpr const char *TAG = "UI_DEVICE";
constexpr size_t MAX_SCAN_AP_RESULTS = 15;

struct CJsonDeleter {
    void operator()(cJSON *ptr) const noexcept
    {
        if (ptr != nullptr) {
            cJSON_Delete(ptr);
        }
    }
};

struct CJsonStringDeleter {
    void operator()(char *ptr) const noexcept
    {
        if (ptr != nullptr) {
            cJSON_free(ptr);
        }
    }
};

using JsonPtr = std::unique_ptr<cJSON, CJsonDeleter>;
using JsonStringPtr = std::unique_ptr<char, CJsonStringDeleter>;

[[nodiscard]] esp_err_t ensure_wifi_sta_ready_for_scan()
{
    if (const esp_err_t err = esp_netif_init(); err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    if (const esp_err_t err = esp_event_loop_create_default();
        err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    esp_netif_t *sta_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta_netif == nullptr) {
        sta_netif = esp_netif_create_default_wifi_sta();
        if (sta_netif == nullptr) {
            return ESP_ERR_NO_MEM;
        }
    }

    wifi_mode_t mode = WIFI_MODE_NULL;
    if (esp_wifi_get_mode(&mode) == ESP_ERR_WIFI_NOT_INIT) {
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        if (const esp_err_t err = esp_wifi_init(&cfg); err != ESP_OK) {
            return err;
        }
    }
    if (const esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA); err != ESP_OK) {
        return err;
    }
    const esp_err_t start_err = esp_wifi_start();
    if (start_err != ESP_OK && start_err != ESP_ERR_WIFI_CONN) {
        return start_err;
    }
    return ESP_OK;
}

void reboot_task(void *arg)
{
    const auto delay_ms = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg));
    vTaskDelay(pdMS_TO_TICKS(delay_ms));
    esp_restart();
}

} // namespace

DeviceInfo DeviceService::load_info() const
{
    const auto factory = ConfigStore::load_factory();
    const esp_app_desc_t *app = esp_app_get_description();
    return DeviceInfo{
        .device_id = factory.device_id,
        .hw_rev = factory.hw_rev,
        .fw = (app != nullptr && app->version[0] != '\0') ? std::string{app->version}
                                                          : std::string{"-"},
    };
}

DeviceConfig DeviceService::load_config() const
{
    const auto cfg = ConfigStore::load();
    return DeviceConfig{
        .provisioned = cfg.provisioned,
        .wifi_ssid = cfg.wifi_ssid,
        .wifi_pass = {},
        .wifi_pass_set = !cfg.wifi_pass.empty(),
        .use_astrbot = cfg.use_astrbot,
        .ab_ws_url = cfg.ab_ws_url,
        .ab_token = {},
        .ab_token_set = !cfg.ab_token.empty(),
        .stt_base_url = cfg.stt_base_url,
        .stt_api_key = {},
        .stt_api_key_set = !cfg.stt_api_key.empty(),
        .stt_model = cfg.stt_model,
        .tts_base_url = cfg.tts_base_url,
        .tts_api_key = {},
        .tts_api_key_set = !cfg.tts_api_key.empty(),
        .tts_model = cfg.tts_model,
        .tts_voice_prompt = cfg.tts_voice_prompt,
        .tts_voice = cfg.tts_voice,
        .tts_optimize_text_preview = cfg.tts_optimize_text_preview,
        .llm_base_url = cfg.llm_base_url,
        .llm_api_key = {},
        .llm_api_key_set = !cfg.llm_api_key.empty(),
        .llm_model = cfg.llm_model,
        .spk_volume = static_cast<int>(cfg.spk_volume),
        .spk_gain = cfg.spk_gain,
    };
}

bool DeviceService::save_config(const DeviceConfig &draft, std::string &err_out) const
{
    const JsonPtr root{cJSON_CreateObject()};
    if (!root) {
        err_out = "保存失败";
        return false;
    }

    cJSON_AddStringToObject(root.get(), "wifi_ssid", draft.wifi_ssid.c_str());
    if (!draft.wifi_pass.empty()) {
        cJSON_AddStringToObject(root.get(), "wifi_pass", draft.wifi_pass.c_str());
    }

    cJSON_AddBoolToObject(root.get(), "use_astrbot", draft.use_astrbot);
    cJSON_AddStringToObject(root.get(), "ab_ws_url", draft.ab_ws_url.c_str());
    if (!draft.ab_token.empty()) {
        cJSON_AddStringToObject(root.get(), "ab_token", draft.ab_token.c_str());
    }

    cJSON_AddStringToObject(root.get(), "stt_base_url", draft.stt_base_url.c_str());
    if (!draft.stt_api_key.empty()) {
        cJSON_AddStringToObject(root.get(), "stt_api_key", draft.stt_api_key.c_str());
    }
    cJSON_AddStringToObject(root.get(), "stt_model", draft.stt_model.c_str());

    cJSON_AddStringToObject(root.get(), "tts_base_url", draft.tts_base_url.c_str());
    if (!draft.tts_api_key.empty()) {
        cJSON_AddStringToObject(root.get(), "tts_api_key", draft.tts_api_key.c_str());
    }
    cJSON_AddStringToObject(root.get(), "tts_model", draft.tts_model.c_str());
    cJSON_AddStringToObject(root.get(), "tts_voice_prompt", draft.tts_voice_prompt.c_str());
    cJSON_AddStringToObject(root.get(), "tts_voice", draft.tts_voice.c_str());
    cJSON_AddBoolToObject(root.get(), "tts_optimize_text_preview", draft.tts_optimize_text_preview);

    cJSON_AddStringToObject(root.get(), "llm_base_url", draft.llm_base_url.c_str());
    if (!draft.llm_api_key.empty()) {
        cJSON_AddStringToObject(root.get(), "llm_api_key", draft.llm_api_key.c_str());
    }
    cJSON_AddStringToObject(root.get(), "llm_model", draft.llm_model.c_str());

    cJSON_AddNumberToObject(root.get(), "spk_volume", draft.spk_volume);
    cJSON_AddNumberToObject(root.get(), "spk_gain", static_cast<double>(draft.spk_gain));

    const JsonStringPtr raw{cJSON_PrintUnformatted(root.get())};
    if (!raw) {
        err_out = "保存失败";
        return false;
    }

    if (const esp_err_t err = ConfigStore::apply_json_patch(raw.get(), err_out); err != ESP_OK) {
        if (err_out.empty()) {
            err_out = std::string{"保存失败: "} + esp_err_to_name(err);
        }
        return false;
    }
    return true;
}

bool DeviceService::reset_config(std::string &err_out) const
{
    if (const esp_err_t err = ConfigStore::reset(); err != ESP_OK) {
        err_out = std::string{"重置失败: "} + esp_err_to_name(err);
        return false;
    }
    return true;
}

bool DeviceService::scan_wifi(std::vector<WifiAp> &aps_out, std::string &err_out) const
{
    aps_out.clear();
    if (const esp_err_t err = ensure_wifi_sta_ready_for_scan(); err != ESP_OK) {
        err_out = std::string{"扫描热点失败: "} + esp_err_to_name(err);
        return false;
    }

    wifi_scan_config_t scan_cfg{};
    scan_cfg.show_hidden = false;
    scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;

    esp_err_t scan_err = esp_wifi_scan_start(&scan_cfg, true);
    if (scan_err == ESP_ERR_WIFI_STATE) {
        (void)esp_wifi_disconnect();
        scan_err = esp_wifi_scan_start(&scan_cfg, true);
    }
    if (scan_err != ESP_OK) {
        err_out = std::string{"扫描热点失败: "} + esp_err_to_name(scan_err);
        return false;
    }

    uint16_t ap_count = 0;
    (void)esp_wifi_scan_get_ap_num(&ap_count);
    std::vector<wifi_ap_record_t> records(ap_count);
    if (ap_count > 0) {
        if (const esp_err_t err = esp_wifi_scan_get_ap_records(&ap_count, records.data());
            err != ESP_OK) {
            err_out = std::string{"扫描热点失败: "} + esp_err_to_name(err);
            return false;
        }
        records.resize(ap_count);
    }

    std::unordered_map<std::string, wifi_ap_record_t> best_by_ssid;
    for (const auto &rec : records) {
        const std::string ssid{reinterpret_cast<const char *>(rec.ssid)};
        if (ssid.empty()) {
            continue;
        }
        const auto it = best_by_ssid.find(ssid);
        if (it == best_by_ssid.end() || rec.rssi > it->second.rssi) {
            best_by_ssid[ssid] = rec;
        }
    }

    aps_out.reserve(best_by_ssid.size());
    for (const auto &[ssid, rec] : best_by_ssid) {
        aps_out.push_back(WifiAp{
            .ssid = ssid,
            .rssi = rec.rssi,
            .auth = rec.authmode != WIFI_AUTH_OPEN,
        });
    }
    std::sort(aps_out.begin(), aps_out.end(), [](const WifiAp &a, const WifiAp &b) {
        return a.rssi > b.rssi;
    });
    if (aps_out.size() > MAX_SCAN_AP_RESULTS) {
        aps_out.resize(MAX_SCAN_AP_RESULTS);
    }
    ESP_LOGI(TAG, "Wi-Fi scan finished, found %u APs", static_cast<unsigned>(aps_out.size()));
    return true;
}

void DeviceService::schedule_reboot(uint32_t delay_ms) const
{
    if (xTaskCreate(&reboot_task,
                    "ui_reboot",
                    2048,
                    reinterpret_cast<void *>(static_cast<uintptr_t>(delay_ms)),
                    5,
                    nullptr) != pdPASS) {
        esp_restart();
    }
}

} // namespace UI::Core::Device
