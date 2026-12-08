#include "ble_config.hpp"
#include "ble_framing.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "cJSON.h"
#include "config_store.hpp"
#include "esp_app_desc.h"
#include "esp_bt.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "os/os_mbuf.h"
#include "sdkconfig.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

namespace BleConfig {

namespace {

constexpr const char *TAG = "ble_config";
constexpr uint16_t INVALID_CONN_HANDLE = 0xFFFF;
constexpr uint32_t WORKER_STACK_BYTES = 8192;
constexpr UBaseType_t WORKER_PRIORITY = 4;
constexpr size_t MAX_SCAN_AP_RESULTS = 15;
constexpr uint32_t REBOOT_DELAY_MS = 350;
constexpr uint32_t NOTIFY_CHUNK_DELAY_MS = 12;

#ifdef CONFIG_MILO_FACTORY_KEY
constexpr std::string_view FACTORY_KEY = CONFIG_MILO_FACTORY_KEY;
#else
constexpr std::string_view FACTORY_KEY = "milo-factory-2026";
#endif

// 128-bit UUIDs in little-endian byte order:
// Service:        4d494c4f-0001-4000-8000-00805f9b34fb
// CHAR_CMD_WRITE: 4d494c4f-0002-4000-8000-00805f9b34fb
// CHAR_RESP_NTF:  4d494c4f-0003-4000-8000-00805f9b34fb
// CHAR_DEV_INFO:  4d494c4f-0004-4000-8000-00805f9b34fb
const ble_uuid128_t UUID_SERVICE = BLE_UUID128_INIT(
    0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80,
    0x00, 0x40, 0x01, 0x00, 0x4f, 0x4c, 0x49, 0x4d);

const ble_uuid128_t UUID_CHAR_CMD_WRITE = BLE_UUID128_INIT(
    0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80,
    0x00, 0x40, 0x02, 0x00, 0x4f, 0x4c, 0x49, 0x4d);

const ble_uuid128_t UUID_CHAR_RESP_NOTIFY = BLE_UUID128_INIT(
    0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80,
    0x00, 0x40, 0x03, 0x00, 0x4f, 0x4c, 0x49, 0x4d);

const ble_uuid128_t UUID_CHAR_DEV_INFO = BLE_UUID128_INIT(
    0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80,
    0x00, 0x40, 0x04, 0x00, 0x4f, 0x4c, 0x49, 0x4d);

struct CJsonDeleter {
    void operator()(cJSON *ptr) const noexcept
    {
        if (ptr) {
            cJSON_Delete(ptr);
        }
    }
};

struct CJsonStringDeleter {
    void operator()(char *ptr) const noexcept
    {
        if (ptr) {
            cJSON_free(ptr);
        }
    }
};

using JsonPtr = std::unique_ptr<cJSON, CJsonDeleter>;
using JsonStringPtr = std::unique_ptr<char, CJsonStringDeleter>;

class MutexLock {
public:
    explicit MutexLock(SemaphoreHandle_t mtx) noexcept : mtx_(mtx)
    {
        if (mtx_) {
            xSemaphoreTake(mtx_, portMAX_DELAY);
        }
    }
    ~MutexLock()
    {
        if (mtx_) {
            xSemaphoreGive(mtx_);
        }
    }
    MutexLock(const MutexLock &) = delete;
    MutexLock &operator=(const MutexLock &) = delete;

private:
    SemaphoreHandle_t mtx_ = nullptr;
};

struct RuntimeState {
    bool started = false;
    std::atomic<bool> stop_requested{false};
    TaskHandle_t worker_task = nullptr;
    uint8_t own_addr_type = 0;
    uint16_t resp_val_handle = 0;
    std::atomic<uint16_t> conn_handle{INVALID_CONN_HANDLE};
    std::atomic<uint16_t> att_mtu{Detail::MIN_ATT_MTU};
    std::atomic<bool> notify_enabled{false};
    std::atomic<uint8_t> tx_seq{0};
    std::atomic<int64_t> last_activity_us{0};
    uint32_t idle_timeout_sec = 0;

    std::string adv_name;
    std::string mac_str;

    SemaphoreHandle_t queue_mtx = nullptr;
    SemaphoreHandle_t queue_sem = nullptr;
    Detail::FrameReassembler reassembler;
    std::deque<std::string> cmd_queue;
};

RuntimeState s_state;

[[nodiscard]] std::string dump_json(const cJSON *root)
{
    if (!root) {
        return "{}";
    }
    const JsonStringPtr raw{cJSON_PrintUnformatted(root)};
    if (!raw) {
        return "{}";
    }
    return std::string{raw.get()};
}

[[nodiscard]] bool constant_time_equals(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) {
        return false;
    }
    uint8_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

void touch_activity() noexcept
{
    s_state.last_activity_us.store(esp_timer_get_time(), std::memory_order_relaxed);
}

void init_identity_strings()
{
    std::array<uint8_t, 6> mac{};
    (void)esp_efuse_mac_get_default(mac.data());

    std::array<char, 20> mac_buf{};
    std::snprintf(mac_buf.data(), mac_buf.size(), "%02X:%02X:%02X:%02X:%02X:%02X",
                  mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    s_state.mac_str = mac_buf.data();

    std::array<char, 20> name_buf{};
    std::snprintf(name_buf.data(), name_buf.size(), "Milo-%02X%02X", mac[4], mac[5]);
    s_state.adv_name = name_buf.data();
}

[[nodiscard]] std::string build_dev_info_json()
{
    const auto factory = ConfigStore::load_factory();
    const esp_app_desc_t *app = esp_app_get_description();

    const JsonPtr root{cJSON_CreateObject()};
    if (!root) {
        return "{}";
    }
    cJSON_AddStringToObject(root.get(), "device_id", factory.device_id.c_str());
    cJSON_AddStringToObject(root.get(), "hw_rev", factory.hw_rev.c_str());
    cJSON_AddStringToObject(root.get(), "fw", app ? app->version : "unknown");
    cJSON_AddStringToObject(root.get(), "mac", s_state.mac_str.c_str());
    cJSON_AddNumberToObject(root.get(), "mtu", s_state.att_mtu.load());
    return dump_json(root.get());
}

void send_notify_payload(std::string_view json_payload)
{
    const uint16_t conn = s_state.conn_handle.load();
    if (conn == INVALID_CONN_HANDLE || !s_state.notify_enabled.load()) {
        ESP_LOGW(TAG, "Skip notify: disconnected or notify disabled");
        return;
    }

    const uint8_t seq = s_state.tx_seq.fetch_add(1);
    const uint16_t mtu = s_state.att_mtu.load();
    const auto frames = Detail::encode_frames(json_payload, seq, mtu);
    if (frames.empty()) {
        ESP_LOGE(TAG, "Response too large to frame (%zu bytes)", json_payload.size());
        return;
    }

    for (size_t i = 0; i < frames.size(); ++i) {
        const auto &pkt = frames[i];
        os_mbuf *om = ble_hs_mbuf_from_flat(pkt.data(), static_cast<uint16_t>(pkt.size()));
        if (!om) {
            ESP_LOGE(TAG, "Failed to allocate mbuf for notify chunk %zu", i);
            return;
        }
        const int rc = ble_gatts_notify_custom(conn, s_state.resp_val_handle, om);
        if (rc != 0) {
            ESP_LOGW(TAG, "ble_gatts_notify_custom failed (rc=%d) at chunk %zu", rc, i);
            return;
        }
        if (i + 1 < frames.size()) {
            vTaskDelay(pdMS_TO_TICKS(NOTIFY_CHUNK_DELAY_MS));
        }
    }
}

[[nodiscard]] std::string make_error_response(std::string_view cmd, std::string_view err_msg)
{
    const JsonPtr root{cJSON_CreateObject()};
    if (!root) {
        return R"({"ok":false,"error":"oom"})";
    }
    cJSON_AddBoolToObject(root.get(), "ok", false);
    if (!cmd.empty()) {
        const std::string cmd_s{cmd};
        cJSON_AddStringToObject(root.get(), "cmd", cmd_s.c_str());
    }
    const std::string err_s{err_msg};
    cJSON_AddStringToObject(root.get(), "error", err_s.c_str());
    return dump_json(root.get());
}

[[nodiscard]] esp_err_t ensure_wifi_sta_ready_for_scan()
{
    if (const esp_err_t err = esp_netif_init(); err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    if (const esp_err_t err = esp_event_loop_create_default();
        err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    static esp_netif_t *s_scan_netif = nullptr;
    if (!s_scan_netif) {
        s_scan_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (!s_scan_netif) {
            s_scan_netif = esp_netif_create_default_wifi_sta();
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

[[nodiscard]] std::string handle_scan_wifi()
{
    if (const esp_err_t err = ensure_wifi_sta_ready_for_scan(); err != ESP_OK) {
        return make_error_response("scan_wifi",
                                   std::string{"wifi init failed: "} + esp_err_to_name(err));
    }

    (void)esp_wifi_disconnect();
    wifi_scan_config_t scan_cfg{};
    scan_cfg.show_hidden = false;
    scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;

    if (const esp_err_t err = esp_wifi_scan_start(&scan_cfg, true); err != ESP_OK) {
        return make_error_response("scan_wifi",
                                   std::string{"wifi scan failed: "} + esp_err_to_name(err));
    }

    uint16_t ap_count = 0;
    (void)esp_wifi_scan_get_ap_num(&ap_count);
    std::vector<wifi_ap_record_t> records(ap_count);
    if (ap_count > 0) {
        if (const esp_err_t err = esp_wifi_scan_get_ap_records(&ap_count, records.data());
            err != ESP_OK) {
            return make_error_response("scan_wifi",
                                       std::string{"get ap records failed: "} +
                                           esp_err_to_name(err));
        }
        records.resize(ap_count);
    }

    // Deduplicate by SSID, keeping strongest RSSI.
    std::unordered_map<std::string, wifi_ap_record_t> best_by_ssid;
    for (const auto &rec : records) {
        const std::string ssid{reinterpret_cast<const char *>(rec.ssid)};
        if (ssid.empty()) {
            continue;
        }
        auto it = best_by_ssid.find(ssid);
        if (it == best_by_ssid.end() || rec.rssi > it->second.rssi) {
            best_by_ssid[ssid] = rec;
        }
    }

    std::vector<wifi_ap_record_t> sorted;
    sorted.reserve(best_by_ssid.size());
    for (const auto &[_, rec] : best_by_ssid) {
        sorted.push_back(rec);
    }
    std::sort(sorted.begin(), sorted.end(), [](const wifi_ap_record_t &a, const wifi_ap_record_t &b) {
        return a.rssi > b.rssi;
    });
    if (sorted.size() > MAX_SCAN_AP_RESULTS) {
        sorted.resize(MAX_SCAN_AP_RESULTS);
    }

    const JsonPtr root{cJSON_CreateObject()};
    if (!root) {
        return make_error_response("scan_wifi", "oom");
    }
    cJSON_AddBoolToObject(root.get(), "ok", true);
    cJSON_AddStringToObject(root.get(), "cmd", "scan_wifi");
    cJSON *aps = cJSON_AddArrayToObject(root.get(), "aps");
    for (const auto &rec : sorted) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "ssid", reinterpret_cast<const char *>(rec.ssid));
        cJSON_AddNumberToObject(item, "rssi", rec.rssi);
        cJSON_AddBoolToObject(item, "auth", rec.authmode != WIFI_AUTH_OPEN);
        cJSON_AddItemToArray(aps, item);
    }
    return dump_json(root.get());
}

void process_command_json(std::string_view raw_json)
{
    touch_activity();
    const JsonPtr root{cJSON_ParseWithLength(raw_json.data(), raw_json.size())};
    if (!root || !cJSON_IsObject(root.get())) {
        send_notify_payload(make_error_response("", "invalid json"));
        return;
    }

    const cJSON *cmd_item = cJSON_GetObjectItemCaseSensitive(root.get(), "cmd");
    if (!cJSON_IsString(cmd_item) || !cmd_item->valuestring) {
        send_notify_payload(make_error_response("", "missing cmd"));
        return;
    }
    const std::string_view cmd{cmd_item->valuestring};
    ESP_LOGI(TAG, "BLE command received: %.*s", static_cast<int>(cmd.size()), cmd.data());

    bool should_reboot = false;
    if (const cJSON *rb = cJSON_GetObjectItemCaseSensitive(root.get(), "reboot");
        cJSON_IsBool(rb)) {
        should_reboot = cJSON_IsTrue(rb);
    }

    if (cmd == "get_config") {
        const auto cfg = ConfigStore::load();
        const std::string cfg_json = ConfigStore::export_masked_json(cfg);
        const JsonPtr resp{cJSON_CreateObject()};
        cJSON_AddBoolToObject(resp.get(), "ok", true);
        cJSON_AddStringToObject(resp.get(), "cmd", "get_config");
        cJSON *parsed_cfg = cJSON_ParseWithLength(cfg_json.data(), cfg_json.size());
        cJSON_AddItemToObject(resp.get(), "config", parsed_cfg ? parsed_cfg : cJSON_CreateObject());
        send_notify_payload(dump_json(resp.get()));
        return;
    }

    if (cmd == "scan_wifi") {
        send_notify_payload(handle_scan_wifi());
        return;
    }

    if (cmd == "set_config") {
        const cJSON *cfg_obj = cJSON_GetObjectItemCaseSensitive(root.get(), "config");
        if (!cJSON_IsObject(cfg_obj)) {
            send_notify_payload(make_error_response("set_config", "missing config object"));
            return;
        }
        const std::string cfg_str = dump_json(cfg_obj);
        std::string err_msg;
        if (ConfigStore::apply_json_patch(cfg_str, err_msg) != ESP_OK) {
            send_notify_payload(make_error_response("set_config", err_msg));
            return;
        }

        const JsonPtr resp{cJSON_CreateObject()};
        cJSON_AddBoolToObject(resp.get(), "ok", true);
        cJSON_AddStringToObject(resp.get(), "cmd", "set_config");
        cJSON_AddBoolToObject(resp.get(), "rebooting", should_reboot);
        send_notify_payload(dump_json(resp.get()));
        if (should_reboot) {
            vTaskDelay(pdMS_TO_TICKS(REBOOT_DELAY_MS));
            esp_restart();
        }
        return;
    }

    if (cmd == "reset_config") {
        if (const esp_err_t err = ConfigStore::reset(); err != ESP_OK) {
            send_notify_payload(make_error_response(
                "reset_config", std::string{"reset failed: "} + esp_err_to_name(err)));
            return;
        }
        const JsonPtr resp{cJSON_CreateObject()};
        cJSON_AddBoolToObject(resp.get(), "ok", true);
        cJSON_AddStringToObject(resp.get(), "cmd", "reset_config");
        cJSON_AddBoolToObject(resp.get(), "rebooting", should_reboot);
        send_notify_payload(dump_json(resp.get()));
        if (should_reboot) {
            vTaskDelay(pdMS_TO_TICKS(REBOOT_DELAY_MS));
            esp_restart();
        }
        return;
    }

    if (cmd == "reboot") {
        const JsonPtr resp{cJSON_CreateObject()};
        cJSON_AddBoolToObject(resp.get(), "ok", true);
        cJSON_AddStringToObject(resp.get(), "cmd", "reboot");
        cJSON_AddBoolToObject(resp.get(), "rebooting", true);
        send_notify_payload(dump_json(resp.get()));
        vTaskDelay(pdMS_TO_TICKS(REBOOT_DELAY_MS));
        esp_restart();
        return;
    }

    if (cmd == "get_factory" || cmd == "set_factory") {
        const cJSON *key_item = cJSON_GetObjectItemCaseSensitive(root.get(), "factory_key");
        if (!cJSON_IsString(key_item) || !key_item->valuestring ||
            !constant_time_equals(key_item->valuestring, FACTORY_KEY)) {
            send_notify_payload(make_error_response(cmd, "invalid factory_key"));
            return;
        }

        if (cmd == "get_factory") {
            const auto fac = ConfigStore::load_factory();
            const std::string fac_json = ConfigStore::export_factory_json(fac);
            const JsonPtr resp{cJSON_CreateObject()};
            cJSON_AddBoolToObject(resp.get(), "ok", true);
            cJSON_AddStringToObject(resp.get(), "cmd", "get_factory");
            cJSON *parsed = cJSON_ParseWithLength(fac_json.data(), fac_json.size());
            cJSON_AddItemToObject(resp.get(), "factory", parsed ? parsed : cJSON_CreateObject());
            send_notify_payload(dump_json(resp.get()));
            return;
        }

        const cJSON *fac_obj = cJSON_GetObjectItemCaseSensitive(root.get(), "factory");
        if (!cJSON_IsObject(fac_obj)) {
            send_notify_payload(make_error_response("set_factory", "missing factory object"));
            return;
        }
        bool allow_unlock = false;
        if (const cJSON *ul = cJSON_GetObjectItemCaseSensitive(root.get(), "unlock");
            cJSON_IsBool(ul)) {
            allow_unlock = cJSON_IsTrue(ul);
        }

        std::string err_msg;
        if (ConfigStore::apply_factory_patch(dump_json(fac_obj), allow_unlock, err_msg) != ESP_OK) {
            send_notify_payload(make_error_response("set_factory", err_msg));
            return;
        }
        const JsonPtr resp{cJSON_CreateObject()};
        cJSON_AddBoolToObject(resp.get(), "ok", true);
        cJSON_AddStringToObject(resp.get(), "cmd", "set_factory");
        cJSON_AddBoolToObject(resp.get(), "rebooting", should_reboot);
        send_notify_payload(dump_json(resp.get()));
        if (should_reboot) {
            vTaskDelay(pdMS_TO_TICKS(REBOOT_DELAY_MS));
            esp_restart();
        }
        return;
    }

    send_notify_payload(make_error_response(cmd, "unknown command"));
}

void cmd_worker_task([[maybe_unused]] void *arg)
{
    while (!s_state.stop_requested.load(std::memory_order_acquire)) {
        (void)xSemaphoreTake(s_state.queue_sem, pdMS_TO_TICKS(1000));
        if (s_state.stop_requested.load(std::memory_order_acquire)) {
            break;
        }

        while (!s_state.stop_requested.load(std::memory_order_acquire)) {
            std::string next_cmd;
            {
                const MutexLock lock(s_state.queue_mtx);
                if (s_state.cmd_queue.empty()) {
                    break;
                }
                next_cmd = std::move(s_state.cmd_queue.front());
                s_state.cmd_queue.pop_front();
            }
            process_command_json(next_cmd);
        }

        if (s_state.stop_requested.load(std::memory_order_acquire)) {
            break;
        }

        if (s_state.idle_timeout_sec > 0 && s_state.conn_handle.load() == INVALID_CONN_HANDLE) {
            const int64_t elapsed_sec =
                (esp_timer_get_time() - s_state.last_activity_us.load()) / 1000000;
            if (elapsed_sec >= static_cast<int64_t>(s_state.idle_timeout_sec)) {
                ESP_LOGW(TAG, "BLE config idle timeout (%lus), rebooting to retry normal startup",
                         static_cast<unsigned long>(s_state.idle_timeout_sec));
                esp_restart();
            }
        }
    }
    s_state.worker_task = nullptr;
    vTaskDelete(nullptr);
}

void start_advertising();

int gap_event_cb(struct ble_gap_event *event, [[maybe_unused]] void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            s_state.conn_handle.store(event->connect.conn_handle);
            s_state.att_mtu.store(Detail::MIN_ATT_MTU);
            s_state.notify_enabled.store(false);
            touch_activity();
            {
                const MutexLock lock(s_state.queue_mtx);
                s_state.reassembler.reset();
            }
            ESP_LOGI(TAG, "BLE client connected (handle=%u)", event->connect.conn_handle);
        } else {
            ESP_LOGW(TAG, "BLE connect failed (status=%d), restarting adv", event->connect.status);
            start_advertising();
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "BLE client disconnected (reason=%d)", event->disconnect.reason);
        s_state.conn_handle.store(INVALID_CONN_HANDLE);
        s_state.notify_enabled.store(false);
        touch_activity();
        {
            const MutexLock lock(s_state.queue_mtx);
            s_state.reassembler.reset();
        }
        start_advertising();
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        start_advertising();
        return 0;

    case BLE_GAP_EVENT_MTU:
        s_state.att_mtu.store(event->mtu.value);
        ESP_LOGI(TAG, "BLE MTU updated: %u", event->mtu.value);
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == s_state.resp_val_handle) {
            s_state.notify_enabled.store(event->subscribe.cur_notify != 0);
            ESP_LOGI(TAG, "BLE notify subscription: %d", event->subscribe.cur_notify);
        }
        return 0;

    default:
        return 0;
    }
}

void start_advertising()
{
    ble_hs_adv_fields fields{};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &UUID_SERVICE;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;

    if (const int rc = ble_gap_adv_set_fields(&fields); rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_set_fields failed (rc=%d)", rc);
        return;
    }

    ble_hs_adv_fields rsp_fields{};
    rsp_fields.name = reinterpret_cast<const uint8_t *>(s_state.adv_name.data());
    rsp_fields.name_len = static_cast<uint8_t>(s_state.adv_name.size());
    rsp_fields.name_is_complete = 1;

    if (const int rc = ble_gap_adv_rsp_set_fields(&rsp_fields); rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_rsp_set_fields failed (rc=%d)", rc);
        return;
    }

    ble_gap_adv_params adv_params{};
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;

    if (const int rc = ble_gap_adv_start(
            s_state.own_addr_type, nullptr, BLE_HS_FOREVER, &adv_params, gap_event_cb, nullptr);
        rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_start failed (rc=%d)", rc);
        return;
    }

    ESP_LOGI(TAG, "Advertising BLE GATT as '%s' (MAC=%s)",
             s_state.adv_name.c_str(), s_state.mac_str.c_str());
}

int gatt_access_cmd_write([[maybe_unused]] uint16_t conn_handle,
                          [[maybe_unused]] uint16_t attr_handle,
                          struct ble_gatt_access_ctxt *ctxt,
                          [[maybe_unused]] void *arg)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    std::vector<uint8_t> buf(len);
    uint16_t copied = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, buf.data(), len, &copied) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    std::string err_msg;
    std::optional<std::string> completed;
    {
        const MutexLock lock(s_state.queue_mtx);
        completed = s_state.reassembler.feed(std::span<const uint8_t>{buf.data(), copied}, err_msg);
        if (completed) {
            s_state.cmd_queue.push_back(std::move(*completed));
        }
    }

    if (!err_msg.empty()) {
        ESP_LOGW(TAG, "BLE frame error: %s", err_msg.c_str());
        send_notify_payload(make_error_response("", err_msg));
        return 0;
    }

    if (completed) {
        xSemaphoreGive(s_state.queue_sem);
    }
    return 0;
}

int gatt_access_resp_notify([[maybe_unused]] uint16_t conn_handle,
                            [[maybe_unused]] uint16_t attr_handle,
                            [[maybe_unused]] struct ble_gatt_access_ctxt *ctxt,
                            [[maybe_unused]] void *arg)
{
    return 0;
}

int gatt_access_dev_info([[maybe_unused]] uint16_t conn_handle,
                         [[maybe_unused]] uint16_t attr_handle,
                         struct ble_gatt_access_ctxt *ctxt,
                         [[maybe_unused]] void *arg)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    const std::string info = build_dev_info_json();
    const int rc = os_mbuf_append(ctxt->om, info.data(), static_cast<uint16_t>(info.size()));
    return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

const struct ble_gatt_chr_def GATT_CHARS[] = {
    {
        .uuid = &UUID_CHAR_CMD_WRITE.u,
        .access_cb = gatt_access_cmd_write,
        .arg = nullptr,
        .descriptors = nullptr,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
        .min_key_size = 0,
        .val_handle = nullptr,
        .cpfd = nullptr,
    },
    {
        .uuid = &UUID_CHAR_RESP_NOTIFY.u,
        .access_cb = gatt_access_resp_notify,
        .arg = nullptr,
        .descriptors = nullptr,
        .flags = BLE_GATT_CHR_F_NOTIFY,
        .min_key_size = 0,
        .val_handle = &s_state.resp_val_handle,
        .cpfd = nullptr,
    },
    {
        .uuid = &UUID_CHAR_DEV_INFO.u,
        .access_cb = gatt_access_dev_info,
        .arg = nullptr,
        .descriptors = nullptr,
        .flags = BLE_GATT_CHR_F_READ,
        .min_key_size = 0,
        .val_handle = nullptr,
        .cpfd = nullptr,
    },
    {
        .uuid = nullptr,
        .access_cb = nullptr,
        .arg = nullptr,
        .descriptors = nullptr,
        .flags = 0,
        .min_key_size = 0,
        .val_handle = nullptr,
        .cpfd = nullptr,
    },
};

const struct ble_gatt_svc_def GATT_SVCS[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &UUID_SERVICE.u,
        .includes = nullptr,
        .characteristics = GATT_CHARS,
    },
    {
        .type = 0,
        .uuid = nullptr,
        .includes = nullptr,
        .characteristics = nullptr,
    },
};

void nimble_on_reset(int reason)
{
    ESP_LOGW(TAG, "NimBLE host reset (reason=%d)", reason);
}

void nimble_on_sync()
{
    if (const int rc = ble_hs_util_ensure_addr(0); rc != 0) {
        ESP_LOGE(TAG, "ble_hs_util_ensure_addr failed (rc=%d)", rc);
        return;
    }
    if (const int rc = ble_hs_id_infer_auto(0, &s_state.own_addr_type); rc != 0) {
        ESP_LOGE(TAG, "ble_hs_id_infer_auto failed (rc=%d)", rc);
        return;
    }
    start_advertising();
}

void nimble_host_task([[maybe_unused]] void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

} // namespace

esp_err_t start(const Options &options)
{
    if (s_state.started) {
        return ESP_OK;
    }

    init_identity_strings();
    s_state.idle_timeout_sec = options.idle_timeout_sec;
    touch_activity();

    s_state.queue_mtx = xSemaphoreCreateMutex();
    s_state.queue_sem = xSemaphoreCreateBinary();
    if (!s_state.queue_mtx || !s_state.queue_sem) {
        return ESP_ERR_NO_MEM;
    }

    if (const esp_err_t err = nimble_port_init(); err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init failed: %s", esp_err_to_name(err));
        return err;
    }

    ble_hs_cfg.reset_cb = nimble_on_reset;
    ble_hs_cfg.sync_cb = nimble_on_sync;
    ble_att_set_preferred_mtu(512);

    ble_svc_gap_init();
    ble_svc_gatt_init();

    if (const int rc = ble_gatts_count_cfg(GATT_SVCS); rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_count_cfg failed (rc=%d)", rc);
        return ESP_FAIL;
    }
    if (const int rc = ble_gatts_add_svcs(GATT_SVCS); rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_add_svcs failed (rc=%d)", rc);
        return ESP_FAIL;
    }
    if (const int rc = ble_svc_gap_device_name_set(s_state.adv_name.c_str()); rc != 0) {
        ESP_LOGW(TAG, "ble_svc_gap_device_name_set failed (rc=%d)", rc);
    }

    s_state.stop_requested.store(false, std::memory_order_release);
    if (xTaskCreate(cmd_worker_task, "ble_cfg_worker", WORKER_STACK_BYTES, nullptr,
                    WORKER_PRIORITY, &s_state.worker_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    nimble_port_freertos_init(nimble_host_task);
    s_state.started = true;
    ESP_LOGI(TAG, "BLE GATT config mode active (idle_timeout=%lus)",
             static_cast<unsigned long>(s_state.idle_timeout_sec));
    return ESP_OK;
}

void stop() noexcept
{
    if (!s_state.started) {
        return;
    }
    ESP_LOGI(TAG, "Stopping BLE GATT config service...");
    s_state.stop_requested.store(true, std::memory_order_release);
    if (s_state.queue_sem != nullptr) {
        xSemaphoreGive(s_state.queue_sem);
    }

    (void)ble_gap_adv_stop();
    if (const int rc = nimble_port_stop(); rc != 0) {
        ESP_LOGW(TAG, "nimble_port_stop returned %d", rc);
    }
    if (const esp_err_t err = nimble_port_deinit(); err != ESP_OK) {
        ESP_LOGW(TAG, "nimble_port_deinit returned %s", esp_err_to_name(err));
    }

    for (int i = 0; i < 50 && s_state.worker_task != nullptr; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (s_state.queue_sem != nullptr) {
        vSemaphoreDelete(s_state.queue_sem);
        s_state.queue_sem = nullptr;
    }
    if (s_state.queue_mtx != nullptr) {
        vSemaphoreDelete(s_state.queue_mtx);
        s_state.queue_mtx = nullptr;
    }
    s_state.cmd_queue.clear();
    s_state.conn_handle.store(INVALID_CONN_HANDLE);
    s_state.notify_enabled.store(false);
    s_state.started = false;
}

bool is_running() noexcept
{
    return s_state.started;
}

void release_bt_memory() noexcept
{
    if (const esp_err_t err = esp_bt_mem_release(ESP_BT_MODE_BTDM); err == ESP_OK) {
        ESP_LOGI(TAG, "Released unused Bluetooth controller memory for voice mode");
    } else if (err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "esp_bt_mem_release returned: %s", esp_err_to_name(err));
    }
}

} // namespace BleConfig
