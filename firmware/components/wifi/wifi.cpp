#include "wifi.hpp"

#include <algorithm>
#include <atomic>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"

namespace WiFi {

namespace {

constexpr const char *TAG = "WIFI";
constexpr EventBits_t CONNECTED_BIT = BIT0;
constexpr EventBits_t FAIL_BIT = BIT1;

struct StaState {
    EventGroupHandle_t event_group = nullptr;
    esp_netif_t *sta_netif = nullptr;
    esp_event_handler_instance_t wifi_event_inst = nullptr;
    esp_event_handler_instance_t ip_event_inst = nullptr;
    bool wifi_inited = false;
    bool wifi_started = false;
    int retry_num = 0;
    int max_retry = DEFAULT_MAX_RETRY;
    bool auto_reconnect = true;
    std::atomic<bool> ever_connected{false};
    std::atomic<bool> connected{false};
};

StaState g_state;

void event_handler([[maybe_unused]] void *arg,
                   esp_event_base_t event_base,
                   int32_t event_id,
                   void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        g_state.connected.store(false, std::memory_order_release);
        const bool keep_reconnecting =
            g_state.auto_reconnect && g_state.ever_connected.load(std::memory_order_acquire);
        if (keep_reconnecting) {
            ++g_state.retry_num;
            ESP_LOGW(TAG, "Wi-Fi lost, auto-reconnecting (attempt %d)...", g_state.retry_num);
            esp_wifi_connect();
        } else if (g_state.retry_num < g_state.max_retry) {
            ++g_state.retry_num;
            ESP_LOGW(TAG, "Wi-Fi disconnected, retrying (%d/%d)...",
                     g_state.retry_num, g_state.max_retry);
            esp_wifi_connect();
        } else if (g_state.event_group) {
            xEventGroupSetBits(g_state.event_group, FAIL_BIT);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        const auto *event = static_cast<const ip_event_got_ip_t *>(event_data);
        ESP_LOGI(TAG, "Wi-Fi connected, IP: " IPSTR, IP2STR(&event->ip_info.ip));
        g_state.retry_num = 0;
        g_state.ever_connected.store(true, std::memory_order_release);
        g_state.connected.store(true, std::memory_order_release);
        if (g_state.event_group) {
            xEventGroupSetBits(g_state.event_group, CONNECTED_BIT);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_LOST_IP) {
        ESP_LOGW(TAG, "Wi-Fi lost IP address");
        g_state.connected.store(false, std::memory_order_release);
    }
}

} // namespace

esp_err_t connect_sta(const StaConfig &config)
{
    if (config.ssid.empty() || config.max_retry < 0) {
        ESP_LOGE(TAG, "Invalid Wi-Fi STA configuration");
        return ESP_ERR_INVALID_ARG;
    }

    disconnect();

    g_state.retry_num = 0;
    g_state.max_retry = config.max_retry;
    g_state.auto_reconnect = config.auto_reconnect;
    g_state.ever_connected.store(false, std::memory_order_release);
    g_state.connected.store(false, std::memory_order_release);

    g_state.event_group = xEventGroupCreate();
    if (!g_state.event_group) {
        return ESP_ERR_NO_MEM;
    }

    if (const auto err = esp_netif_init(); err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_netif_init failed: %s", esp_err_to_name(err));
        disconnect();
        return err;
    }

    if (const auto err = esp_event_loop_create_default();
        err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_event_loop_create_default failed: %s", esp_err_to_name(err));
        disconnect();
        return err;
    }

    g_state.sta_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!g_state.sta_netif) {
        g_state.sta_netif = esp_netif_create_default_wifi_sta();
    }
    if (!g_state.sta_netif) {
        ESP_LOGE(TAG, "esp_netif_create_default_wifi_sta failed");
        disconnect();
        return ESP_ERR_NO_MEM;
    }

    wifi_mode_t existing_mode = WIFI_MODE_NULL;
    if (esp_wifi_get_mode(&existing_mode) == ESP_ERR_WIFI_NOT_INIT) {
        const wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
        if (const auto err = esp_wifi_init(&init_cfg); err != ESP_OK) {
            ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(err));
            disconnect();
            return err;
        }
    } else {
        (void)esp_wifi_stop();
    }
    g_state.wifi_inited = true;

    if (const auto err = esp_event_handler_instance_register(
            WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, nullptr, &g_state.wifi_event_inst);
        err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register WIFI_EVENT handler: %s", esp_err_to_name(err));
        disconnect();
        return err;
    }
    if (const auto err = esp_event_handler_instance_register(
            IP_EVENT, ESP_EVENT_ANY_ID, &event_handler, nullptr, &g_state.ip_event_inst);
        err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register IP_EVENT handler: %s", esp_err_to_name(err));
        disconnect();
        return err;
    }

    wifi_config_t wifi_cfg{};
    if (config.ssid.size() > sizeof(wifi_cfg.sta.ssid) ||
        config.password.size() > sizeof(wifi_cfg.sta.password)) {
        ESP_LOGE(TAG, "Wi-Fi SSID or password exceeds maximum allowed length");
        disconnect();
        return ESP_ERR_INVALID_ARG;
    }
    std::copy_n(config.ssid.data(), config.ssid.size(), wifi_cfg.sta.ssid);
    std::copy_n(config.password.data(), config.password.size(), wifi_cfg.sta.password);
    wifi_cfg.sta.threshold.authmode =
        config.password.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;

    if (const auto err = esp_wifi_set_mode(WIFI_MODE_STA); err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_mode failed: %s", esp_err_to_name(err));
        disconnect();
        return err;
    }
    if (const auto err = esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_config failed: %s", esp_err_to_name(err));
        disconnect();
        return err;
    }
    if (const auto err = esp_wifi_start(); err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
        disconnect();
        return err;
    }
    g_state.wifi_started = true;

    if (config.disable_power_save) {
        if (const auto err = esp_wifi_set_ps(WIFI_PS_NONE); err != ESP_OK) {
            ESP_LOGW(TAG, "esp_wifi_set_ps(WIFI_PS_NONE) failed: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "Wi-Fi power save disabled (WIFI_PS_NONE)");
        }
    }

    ESP_LOGI(TAG, "Connecting to Wi-Fi SSID: %.*s",
             static_cast<int>(config.ssid.size()), config.ssid.data());
    const EventBits_t bits = xEventGroupWaitBits(g_state.event_group,
                                                 CONNECTED_BIT | FAIL_BIT,
                                                 pdFALSE,
                                                 pdFALSE,
                                                 portMAX_DELAY);

    if (bits & CONNECTED_BIT) {
        return ESP_OK;
    }

    ESP_LOGE(TAG, "Failed to connect to Wi-Fi SSID: %.*s",
             static_cast<int>(config.ssid.size()), config.ssid.data());
    disconnect();
    return ESP_FAIL;
}

bool is_connected() noexcept
{
    return g_state.connected.load(std::memory_order_acquire);
}

void disconnect() noexcept
{
    if (g_state.wifi_event_inst) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, g_state.wifi_event_inst);
        g_state.wifi_event_inst = nullptr;
    }
    if (g_state.ip_event_inst) {
        esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, g_state.ip_event_inst);
        g_state.ip_event_inst = nullptr;
    }
    if (g_state.wifi_started) {
        esp_wifi_stop();
        g_state.wifi_started = false;
    }
    if (g_state.wifi_inited) {
        esp_wifi_deinit();
        g_state.wifi_inited = false;
    }
    if (g_state.sta_netif) {
        esp_netif_destroy_default_wifi(g_state.sta_netif);
        g_state.sta_netif = nullptr;
    }
    if (g_state.event_group) {
        vEventGroupDelete(g_state.event_group);
        g_state.event_group = nullptr;
    }
    g_state.retry_num = 0;
    g_state.ever_connected.store(false, std::memory_order_release);
    g_state.connected.store(false, std::memory_order_release);
}

} // namespace WiFi
