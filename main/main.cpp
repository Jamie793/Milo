#include <algorithm>
#include <array>
#include <cstdio>
#include <string_view>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

#include "llm.hpp"
#include "secrets.hpp"
#include "system_prompt.hpp"

namespace {

constexpr const char *TAG = "milo_main";

constexpr int WIFI_MAX_RETRY = 5;

constexpr EventBits_t WIFI_CONNECTED_BIT = BIT0;
constexpr EventBits_t WIFI_FAIL_BIT = BIT1;

EventGroupHandle_t s_wifi_event_group = nullptr;
int s_retry_num = 0;

void wifi_event_handler([[maybe_unused]] void *arg,
                        esp_event_base_t event_base,
                        int32_t event_id,
                        void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_retry_num < WIFI_MAX_RETRY) {
            s_retry_num++;
            ESP_LOGW(TAG, "Wi-Fi disconnected, retrying (%d/%d)...", s_retry_num, WIFI_MAX_RETRY);
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        const auto *event = static_cast<const ip_event_got_ip_t *>(event_data);
        ESP_LOGI(TAG, "Wi-Fi connected, IP: " IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_num = 0;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

[[nodiscard]] esp_err_t wifi_connect_sta()
{
    s_wifi_event_group = xEventGroupCreate();
    if (!s_wifi_event_group) {
        return ESP_ERR_NO_MEM;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, nullptr, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, nullptr, nullptr));

    wifi_config_t wifi_cfg{};
    std::copy_n(Milo::Secrets::WIFI_SSID.data(),
                std::min(Milo::Secrets::WIFI_SSID.size(), sizeof(wifi_cfg.sta.ssid) - 1),
                wifi_cfg.sta.ssid);
    std::copy_n(Milo::Secrets::WIFI_PASS.data(),
                std::min(Milo::Secrets::WIFI_PASS.size(), sizeof(wifi_cfg.sta.password) - 1),
                wifi_cfg.sta.password);
    wifi_cfg.sta.threshold.authmode =
        Milo::Secrets::WIFI_PASS.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Connecting to Wi-Fi SSID: %.*s",
             static_cast<int>(Milo::Secrets::WIFI_SSID.size()), Milo::Secrets::WIFI_SSID.data());
    const EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
                                                 WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                                 pdFALSE,
                                                 pdFALSE,
                                                 portMAX_DELAY);

    if (bits & WIFI_CONNECTED_BIT) {
        return ESP_OK;
    }
    ESP_LOGE(TAG, "Failed to connect to Wi-Fi SSID: %.*s",
             static_cast<int>(Milo::Secrets::WIFI_SSID.size()), Milo::Secrets::WIFI_SSID.data());
    return ESP_FAIL;
}

void llm_test_task([[maybe_unused]] void *arg)
{
    LLM::Config cfg;
    cfg.base_url = std::string{Milo::Secrets::LLM_BASE_URL};
    cfg.api_key = std::string{Milo::Secrets::LLM_API_KEY};
    cfg.model = std::string{Milo::Secrets::LLM_MODEL};
    cfg.timeout_ms = 60000;

    LLM::Client client{std::move(cfg)};

    LLM::Params params;
    params.temperature = 0.7f;
    params.max_tokens = 512;
    params.custom["stream_options"] = LLM::RawJson{R"({"include_usage":true})"};

    const std::array messages = {
        LLM::Message::system(Milo::SYSTEM_PROMPT),
        LLM::Message::user("请用三句话介绍一下你自己。"),
    };

    ESP_LOGI(TAG, "Starting LLM streaming request to %.*s (model=%.*s)...",
             static_cast<int>(Milo::Secrets::LLM_BASE_URL.size()),
             Milo::Secrets::LLM_BASE_URL.data(),
             static_cast<int>(Milo::Secrets::LLM_MODEL.size()),
             Milo::Secrets::LLM_MODEL.data());

    bool in_reasoning = false;
    bool in_content = false;

    const esp_err_t err = client.chat_stream(
        messages,
        [&](const LLM::StreamEvent &event) -> bool {
            switch (event.type) {
            case LLM::StreamEventType::Reasoning:
                if (!in_reasoning) {
                    std::printf("\n[Reasoning] ");
                    in_reasoning = true;
                }
                std::fwrite(event.delta.data(), 1, event.delta.size(), stdout);
                std::fflush(stdout);
                break;

            case LLM::StreamEventType::Content:
                if (!in_content) {
                    std::printf("\n[Assistant] ");
                    in_content = true;
                }
                std::fwrite(event.delta.data(), 1, event.delta.size(), stdout);
                std::fflush(stdout);
                break;

            case LLM::StreamEventType::Usage:
                ESP_LOGI(TAG, "Usage: prompt=%d, completion=%d, total=%d",
                         event.usage.prompt_tokens,
                         event.usage.completion_tokens,
                         event.usage.total_tokens);
                break;

            case LLM::StreamEventType::Done:
                std::printf("\n");
                std::fflush(stdout);
                ESP_LOGI(TAG, "Stream done (finish_reason=%.*s)",
                         static_cast<int>(event.finish_reason.size()),
                         event.finish_reason.data());
                break;

            case LLM::StreamEventType::Error:
                std::printf("\n");
                std::fflush(stdout);
                ESP_LOGE(TAG, "Stream error (http=%d): %.*s",
                         event.http_status,
                         static_cast<int>(event.delta.size()),
                         event.delta.data());
                break;
            }
            return true;
        },
        params);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "chat_stream failed: %s", esp_err_to_name(err));
    }

    vTaskDelete(nullptr);
}

} // namespace

extern "C" void app_main()
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    if (wifi_connect_sta() != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi not connected, aborting LLM test.");
        return;
    }

    // HTTPS + cJSON 需要较大栈空间，使用独立任务（10KB 栈）运行测试
    xTaskCreate(llm_test_task, "llm_test", 10240, nullptr, 5, nullptr);
}
