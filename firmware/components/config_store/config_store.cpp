#include "config_store.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "nvs.h"
#include "nvs_flash.h"

namespace ConfigStore {

namespace {

constexpr const char *TAG = "config_store";

constexpr const char *KEY_PROVISIONED = "provisioned";
constexpr const char *KEY_WIFI_SSID = "wifi_ssid";
constexpr const char *KEY_WIFI_PASS = "wifi_pass";
constexpr const char *KEY_WIFI_SSID_BAK = "wifi_ssid_bak";
constexpr const char *KEY_WIFI_PASS_BAK = "wifi_pass_bak";
constexpr const char *KEY_USE_ASTRBOT = "use_astrbot";
constexpr const char *KEY_AB_WS_URL = "ab_ws_url";
constexpr const char *KEY_AB_TOKEN = "ab_token";
constexpr const char *KEY_STT_BASE_URL = "stt_base_url";
constexpr const char *KEY_STT_API_KEY = "stt_api_key";
constexpr const char *KEY_STT_MODEL = "stt_model";
constexpr const char *KEY_TTS_BASE_URL = "tts_base_url";
constexpr const char *KEY_TTS_API_KEY = "tts_api_key";
constexpr const char *KEY_TTS_MODEL = "tts_model";
constexpr const char *KEY_TTS_VOICE_PROMPT = "tts_vprompt";
constexpr const char *KEY_TTS_VOICE = "tts_voice";
constexpr const char *KEY_TTS_OPTIMIZE_TEXT = "tts_opt_txt";
constexpr const char *JSON_KEY_TTS_VOICE_PROMPT = "tts_voice_prompt";
constexpr const char *JSON_KEY_TTS_OPTIMIZE_TEXT = "tts_optimize_text_preview";
constexpr const char *KEY_LLM_BASE_URL = "llm_base_url";
constexpr const char *KEY_LLM_API_KEY = "llm_api_key";
constexpr const char *KEY_LLM_MODEL = "llm_model";
constexpr const char *KEY_SPK_VOLUME = "spk_volume";
constexpr const char *KEY_SPK_GAIN_X100 = "spk_gain_x100";

constexpr const char *KEY_DEVICE_ID = "device_id";
constexpr const char *KEY_HW_REV = "hw_rev";
constexpr const char *KEY_FACTORY_LOCK = "factory_lock";

constexpr float MIN_SPEAKER_GAIN = 0.5f;
constexpr float MAX_SPEAKER_GAIN = 3.0f;
constexpr size_t MAX_DEVICE_ID_LEN = 64;
constexpr size_t MAX_HW_REV_LEN = 32;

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

class NvsGuard {
public:
    NvsGuard() = default;
    ~NvsGuard() { close(); }

    NvsGuard(const NvsGuard &) = delete;
    NvsGuard &operator=(const NvsGuard &) = delete;

    [[nodiscard]] esp_err_t open(const char *ns, nvs_open_mode_t mode) noexcept
    {
        close();
        const esp_err_t err = nvs_open_from_partition(PARTITION_LABEL, ns, mode, &handle_);
        if (err == ESP_OK) {
            opened_ = true;
        }
        return err;
    }

    void close() noexcept
    {
        if (opened_) {
            nvs_close(handle_);
            handle_ = 0;
            opened_ = false;
        }
    }

    [[nodiscard]] nvs_handle_t get() const noexcept { return handle_; }

private:
    nvs_handle_t handle_ = 0;
    bool opened_ = false;
};

[[nodiscard]] std::string read_nvs_str(nvs_handle_t handle, const char *key)
{
    size_t required = 0;
    if (nvs_get_str(handle, key, nullptr, &required) != ESP_OK || required <= 1) {
        return {};
    }
    std::string value(required - 1, '\0');
    if (nvs_get_str(handle, key, value.data(), &required) != ESP_OK) {
        return {};
    }
    return value;
}

[[nodiscard]] bool read_nvs_bool(nvs_handle_t handle, const char *key, bool fallback) noexcept
{
    uint8_t raw = 0;
    if (nvs_get_u8(handle, key, &raw) != ESP_OK) {
        return fallback;
    }
    return raw != 0;
}

[[nodiscard]] uint8_t read_nvs_u8(nvs_handle_t handle, const char *key, uint8_t fallback) noexcept
{
    uint8_t raw = fallback;
    if (nvs_get_u8(handle, key, &raw) != ESP_OK) {
        return fallback;
    }
    return raw;
}

[[nodiscard]] float read_nvs_gain(nvs_handle_t handle, const char *key, float fallback) noexcept
{
    uint32_t x100 = 0;
    if (nvs_get_u32(handle, key, &x100) != ESP_OK) {
        return fallback;
    }
    const float gain = static_cast<float>(x100) / 100.0f;
    return std::clamp(gain, MIN_SPEAKER_GAIN, MAX_SPEAKER_GAIN);
}

[[nodiscard]] esp_err_t write_str_if_present(nvs_handle_t handle,
                                             const cJSON *root,
                                             const char *key,
                                             bool skip_if_empty,
                                             std::string &err_out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!item) {
        return ESP_OK;
    }
    if (!cJSON_IsString(item) || !item->valuestring) {
        err_out = std::string{"field '"} + key + "' must be a string";
        return ESP_ERR_INVALID_ARG;
    }
    const std::string_view val{item->valuestring};
    if (skip_if_empty && val.empty()) {
        return ESP_OK;
    }
    const esp_err_t err = nvs_set_str(handle, key, item->valuestring);
    if (err != ESP_OK) {
        err_out = std::string{"failed to save '"} + key + "': " + esp_err_to_name(err);
    }
    return err;
}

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

} // namespace

esp_err_t init()
{
    esp_err_t err = nvs_flash_init_partition(PARTITION_LABEL);
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Partition '%s' needs erase (%s), re-initializing",
                 PARTITION_LABEL, esp_err_to_name(err));
        if (const esp_err_t erase_err = nvs_flash_erase_partition(PARTITION_LABEL);
            erase_err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to erase partition '%s': %s",
                     PARTITION_LABEL, esp_err_to_name(erase_err));
            return erase_err;
        }
        err = nvs_flash_init_partition(PARTITION_LABEL);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to init partition '%s': %s",
                 PARTITION_LABEL, esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "Config partition '%s' ready", PARTITION_LABEL);
    return ESP_OK;
}

std::string default_device_id()
{
    std::array<uint8_t, 6> mac{};
    if (esp_efuse_mac_get_default(mac.data()) != ESP_OK) {
        return "Milo_000000";
    }
    std::array<char, 24> buf{};
    std::snprintf(buf.data(), buf.size(), "Milo_%02X%02X%02X", mac[3], mac[4], mac[5]);
    return std::string{buf.data()};
}

bool is_provisioned()
{
    NvsGuard nvs;
    if (nvs.open(USER_NAMESPACE, NVS_READONLY) != ESP_OK) {
        return false;
    }
    return read_nvs_bool(nvs.get(), KEY_PROVISIONED, false);
}

RuntimeConfig load()
{
    RuntimeConfig cfg{};
    NvsGuard nvs;
    if (nvs.open(USER_NAMESPACE, NVS_READONLY) != ESP_OK) {
        return cfg;
    }

    cfg.provisioned = read_nvs_bool(nvs.get(), KEY_PROVISIONED, false);
    cfg.wifi_ssid = read_nvs_str(nvs.get(), KEY_WIFI_SSID);
    cfg.wifi_pass = read_nvs_str(nvs.get(), KEY_WIFI_PASS);

    cfg.use_astrbot = read_nvs_bool(nvs.get(), KEY_USE_ASTRBOT, false);
    cfg.ab_ws_url = read_nvs_str(nvs.get(), KEY_AB_WS_URL);
    cfg.ab_token = read_nvs_str(nvs.get(), KEY_AB_TOKEN);

    cfg.stt_base_url = read_nvs_str(nvs.get(), KEY_STT_BASE_URL);
    cfg.stt_api_key = read_nvs_str(nvs.get(), KEY_STT_API_KEY);
    cfg.stt_model = read_nvs_str(nvs.get(), KEY_STT_MODEL);

    cfg.tts_base_url = read_nvs_str(nvs.get(), KEY_TTS_BASE_URL);
    cfg.tts_api_key = read_nvs_str(nvs.get(), KEY_TTS_API_KEY);
    cfg.tts_model = read_nvs_str(nvs.get(), KEY_TTS_MODEL);
    cfg.tts_voice_prompt = read_nvs_str(nvs.get(), KEY_TTS_VOICE_PROMPT);
    cfg.tts_voice = read_nvs_str(nvs.get(), KEY_TTS_VOICE);
    cfg.tts_optimize_text_preview = read_nvs_bool(nvs.get(), KEY_TTS_OPTIMIZE_TEXT, false);

    cfg.llm_base_url = read_nvs_str(nvs.get(), KEY_LLM_BASE_URL);
    cfg.llm_api_key = read_nvs_str(nvs.get(), KEY_LLM_API_KEY);
    cfg.llm_model = read_nvs_str(nvs.get(), KEY_LLM_MODEL);

    cfg.spk_volume = std::min<uint8_t>(
        100, read_nvs_u8(nvs.get(), KEY_SPK_VOLUME, DEFAULT_SPEAKER_VOLUME));
    cfg.spk_gain = read_nvs_gain(nvs.get(), KEY_SPK_GAIN_X100, DEFAULT_SPEAKER_GAIN);
    return cfg;
}

esp_err_t apply_json_patch(std::string_view json_str, std::string &err_out)
{
    err_out.clear();
    const JsonPtr root{cJSON_ParseWithLength(json_str.data(), json_str.size())};
    if (!root || !cJSON_IsObject(root.get())) {
        err_out = "config payload must be a JSON object";
        return ESP_ERR_INVALID_ARG;
    }

    NvsGuard nvs;
    if (const esp_err_t err = nvs.open(USER_NAMESPACE, NVS_READWRITE); err != ESP_OK) {
        err_out = std::string{"nvs open failed: "} + esp_err_to_name(err);
        return err;
    }

    struct StringFieldSpec {
        const char *key;
        bool skip_if_empty;
    };
    constexpr std::array<StringFieldSpec, 14> STRING_FIELDS{{
        {KEY_WIFI_SSID, false},
        {KEY_WIFI_PASS, true},
        {KEY_AB_WS_URL, false},
        {KEY_AB_TOKEN, true},
        {KEY_STT_BASE_URL, false},
        {KEY_STT_API_KEY, true},
        {KEY_STT_MODEL, false},
        {KEY_TTS_BASE_URL, false},
        {KEY_TTS_API_KEY, true},
        {KEY_TTS_MODEL, false},
        {KEY_TTS_VOICE, false},
        {KEY_LLM_BASE_URL, false},
        {KEY_LLM_API_KEY, true},
        {KEY_LLM_MODEL, false},
    }};

    for (const auto &field : STRING_FIELDS) {
        if (const esp_err_t err = write_str_if_present(
                nvs.get(), root.get(), field.key, field.skip_if_empty, err_out);
            err != ESP_OK) {
            return err;
        }
    }

    if (const cJSON *item = cJSON_GetObjectItemCaseSensitive(root.get(), JSON_KEY_TTS_VOICE_PROMPT);
        item) {
        if (!cJSON_IsString(item) || !item->valuestring) {
            err_out = "field 'tts_voice_prompt' must be a string";
            return ESP_ERR_INVALID_ARG;
        }
        if (const esp_err_t err = nvs_set_str(nvs.get(), KEY_TTS_VOICE_PROMPT, item->valuestring);
            err != ESP_OK) {
            err_out = std::string{"failed to save 'tts_voice_prompt': "} + esp_err_to_name(err);
            return err;
        }
    }

    if (const cJSON *item =
            cJSON_GetObjectItemCaseSensitive(root.get(), JSON_KEY_TTS_OPTIMIZE_TEXT);
        item) {
        if (!cJSON_IsBool(item)) {
            err_out = "field 'tts_optimize_text_preview' must be a boolean";
            return ESP_ERR_INVALID_ARG;
        }
        if (const esp_err_t err = nvs_set_u8(
                nvs.get(), KEY_TTS_OPTIMIZE_TEXT, cJSON_IsTrue(item) ? 1 : 0);
            err != ESP_OK) {
            err_out = std::string{"failed to save 'tts_optimize_text_preview': "} +
                      esp_err_to_name(err);
            return err;
        }
    }

    if (const cJSON *item = cJSON_GetObjectItemCaseSensitive(root.get(), KEY_USE_ASTRBOT); item) {
        if (!cJSON_IsBool(item)) {
            err_out = "field 'use_astrbot' must be a boolean";
            return ESP_ERR_INVALID_ARG;
        }
        if (const esp_err_t err = nvs_set_u8(
                nvs.get(), KEY_USE_ASTRBOT, cJSON_IsTrue(item) ? 1 : 0);
            err != ESP_OK) {
            err_out = std::string{"failed to save 'use_astrbot': "} + esp_err_to_name(err);
            return err;
        }
    }

    if (const cJSON *item = cJSON_GetObjectItemCaseSensitive(root.get(), KEY_SPK_VOLUME); item) {
        if (!cJSON_IsNumber(item)) {
            err_out = "field 'spk_volume' must be a number";
            return ESP_ERR_INVALID_ARG;
        }
        const int clamped = std::clamp(static_cast<int>(std::lround(item->valuedouble)), 0, 100);
        if (const esp_err_t err = nvs_set_u8(
                nvs.get(), KEY_SPK_VOLUME, static_cast<uint8_t>(clamped));
            err != ESP_OK) {
            err_out = std::string{"failed to save 'spk_volume': "} + esp_err_to_name(err);
            return err;
        }
    }

    if (const cJSON *item = cJSON_GetObjectItemCaseSensitive(root.get(), "spk_gain"); item) {
        if (!cJSON_IsNumber(item)) {
            err_out = "field 'spk_gain' must be a number";
            return ESP_ERR_INVALID_ARG;
        }
        const float clamped = std::clamp(
            static_cast<float>(item->valuedouble), MIN_SPEAKER_GAIN, MAX_SPEAKER_GAIN);
        const auto x100 = static_cast<uint32_t>(std::lround(clamped * 100.0f));
        if (const esp_err_t err = nvs_set_u32(nvs.get(), KEY_SPK_GAIN_X100, x100); err != ESP_OK) {
            err_out = std::string{"failed to save 'spk_gain': "} + esp_err_to_name(err);
            return err;
        }
    }

    // Mark device as provisioned once a non-empty Wi-Fi SSID is stored.
    const std::string effective_ssid = read_nvs_str(nvs.get(), KEY_WIFI_SSID);
    if (!effective_ssid.empty()) {
        if (const esp_err_t err = nvs_set_u8(nvs.get(), KEY_PROVISIONED, 1); err != ESP_OK) {
            err_out = std::string{"failed to save 'provisioned': "} + esp_err_to_name(err);
            return err;
        }
    }

    if (const esp_err_t err = nvs_commit(nvs.get()); err != ESP_OK) {
        err_out = std::string{"nvs commit failed: "} + esp_err_to_name(err);
        return err;
    }

    ESP_LOGI(TAG, "User config updated (provisioned=%d)", effective_ssid.empty() ? 0 : 1);
    return ESP_OK;
}

std::string export_masked_json(const RuntimeConfig &cfg)
{
    const JsonPtr root{cJSON_CreateObject()};
    if (!root) {
        return "{}";
    }

    cJSON_AddBoolToObject(root.get(), KEY_PROVISIONED, cfg.provisioned);
    cJSON_AddStringToObject(root.get(), KEY_WIFI_SSID, cfg.wifi_ssid.c_str());
    cJSON_AddStringToObject(root.get(), KEY_WIFI_PASS, cfg.wifi_pass.c_str());
    cJSON_AddBoolToObject(root.get(), "wifi_pass_set", !cfg.wifi_pass.empty());

    cJSON_AddBoolToObject(root.get(), KEY_USE_ASTRBOT, cfg.use_astrbot);
    cJSON_AddStringToObject(root.get(), KEY_AB_WS_URL, cfg.ab_ws_url.c_str());
    cJSON_AddStringToObject(root.get(), KEY_AB_TOKEN, cfg.ab_token.c_str());
    cJSON_AddBoolToObject(root.get(), "ab_token_set", !cfg.ab_token.empty());

    cJSON_AddStringToObject(root.get(), KEY_STT_BASE_URL, cfg.stt_base_url.c_str());
    cJSON_AddStringToObject(root.get(), KEY_STT_API_KEY, cfg.stt_api_key.c_str());
    cJSON_AddBoolToObject(root.get(), "stt_api_key_set", !cfg.stt_api_key.empty());
    cJSON_AddStringToObject(root.get(), KEY_STT_MODEL, cfg.stt_model.c_str());

    cJSON_AddStringToObject(root.get(), KEY_TTS_BASE_URL, cfg.tts_base_url.c_str());
    cJSON_AddStringToObject(root.get(), KEY_TTS_API_KEY, cfg.tts_api_key.c_str());
    cJSON_AddBoolToObject(root.get(), "tts_api_key_set", !cfg.tts_api_key.empty());
    cJSON_AddStringToObject(root.get(), KEY_TTS_MODEL, cfg.tts_model.c_str());
    cJSON_AddStringToObject(root.get(), JSON_KEY_TTS_VOICE_PROMPT, cfg.tts_voice_prompt.c_str());
    cJSON_AddStringToObject(root.get(), KEY_TTS_VOICE, cfg.tts_voice.c_str());
    cJSON_AddBoolToObject(
        root.get(), JSON_KEY_TTS_OPTIMIZE_TEXT, cfg.tts_optimize_text_preview);

    cJSON_AddStringToObject(root.get(), KEY_LLM_BASE_URL, cfg.llm_base_url.c_str());
    cJSON_AddStringToObject(root.get(), KEY_LLM_API_KEY, cfg.llm_api_key.c_str());
    cJSON_AddBoolToObject(root.get(), "llm_api_key_set", !cfg.llm_api_key.empty());
    cJSON_AddStringToObject(root.get(), KEY_LLM_MODEL, cfg.llm_model.c_str());

    cJSON_AddNumberToObject(root.get(), KEY_SPK_VOLUME, cfg.spk_volume);
    cJSON_AddNumberToObject(root.get(), "spk_gain", static_cast<double>(cfg.spk_gain));

    return dump_json(root.get());
}

esp_err_t reset()
{
    NvsGuard nvs;
    if (const esp_err_t err = nvs.open(USER_NAMESPACE, NVS_READWRITE); err != ESP_OK) {
        return err;
    }
    if (const esp_err_t err = nvs_erase_all(nvs.get()); err != ESP_OK) {
        return err;
    }
    if (const esp_err_t err = nvs_commit(nvs.get()); err != ESP_OK) {
        return err;
    }
    ESP_LOGW(TAG, "User namespace '%s' reset (factory namespace preserved)", USER_NAMESPACE);
    return ESP_OK;
}

FactoryConfig load_factory()
{
    FactoryConfig cfg{};
    cfg.device_id = default_device_id();

    NvsGuard nvs;
    if (nvs.open(FACTORY_NAMESPACE, NVS_READONLY) != ESP_OK) {
        return cfg;
    }

    if (auto id = read_nvs_str(nvs.get(), KEY_DEVICE_ID); !id.empty()) {
        cfg.device_id = std::move(id);
    }
    if (auto rev = read_nvs_str(nvs.get(), KEY_HW_REV); !rev.empty()) {
        cfg.hw_rev = std::move(rev);
    }
    cfg.factory_lock = read_nvs_bool(nvs.get(), KEY_FACTORY_LOCK, false);
    return cfg;
}

esp_err_t apply_factory_patch(std::string_view json_str,
                              bool allow_unlock,
                              std::string &err_out)
{
    err_out.clear();
    const JsonPtr root{cJSON_ParseWithLength(json_str.data(), json_str.size())};
    if (!root || !cJSON_IsObject(root.get())) {
        err_out = "factory payload must be a JSON object";
        return ESP_ERR_INVALID_ARG;
    }

    NvsGuard nvs;
    if (const esp_err_t err = nvs.open(FACTORY_NAMESPACE, NVS_READWRITE); err != ESP_OK) {
        err_out = std::string{"nvs open failed: "} + esp_err_to_name(err);
        return err;
    }

    const bool currently_locked = read_nvs_bool(nvs.get(), KEY_FACTORY_LOCK, false);
    if (currently_locked && !allow_unlock) {
        err_out = "factory locked";
        return ESP_ERR_INVALID_STATE;
    }

    if (const cJSON *item = cJSON_GetObjectItemCaseSensitive(root.get(), KEY_DEVICE_ID); item) {
        if (!cJSON_IsString(item) || !item->valuestring) {
            err_out = "field 'device_id' must be a string";
            return ESP_ERR_INVALID_ARG;
        }
        const std::string_view val{item->valuestring};
        if (val.empty() || val.size() > MAX_DEVICE_ID_LEN) {
            err_out = "field 'device_id' length must be 1..64";
            return ESP_ERR_INVALID_ARG;
        }
        if (const esp_err_t err = nvs_set_str(nvs.get(), KEY_DEVICE_ID, item->valuestring);
            err != ESP_OK) {
            err_out = std::string{"failed to save 'device_id': "} + esp_err_to_name(err);
            return err;
        }
    }

    if (const cJSON *item = cJSON_GetObjectItemCaseSensitive(root.get(), KEY_HW_REV); item) {
        if (!cJSON_IsString(item) || !item->valuestring) {
            err_out = "field 'hw_rev' must be a string";
            return ESP_ERR_INVALID_ARG;
        }
        const std::string_view val{item->valuestring};
        if (val.empty() || val.size() > MAX_HW_REV_LEN) {
            err_out = "field 'hw_rev' length must be 1..32";
            return ESP_ERR_INVALID_ARG;
        }
        if (const esp_err_t err = nvs_set_str(nvs.get(), KEY_HW_REV, item->valuestring);
            err != ESP_OK) {
            err_out = std::string{"failed to save 'hw_rev': "} + esp_err_to_name(err);
            return err;
        }
    }

    if (const cJSON *item = cJSON_GetObjectItemCaseSensitive(root.get(), KEY_FACTORY_LOCK); item) {
        if (!cJSON_IsBool(item)) {
            err_out = "field 'factory_lock' must be a boolean";
            return ESP_ERR_INVALID_ARG;
        }
        if (const esp_err_t err = nvs_set_u8(
                nvs.get(), KEY_FACTORY_LOCK, cJSON_IsTrue(item) ? 1 : 0);
            err != ESP_OK) {
            err_out = std::string{"failed to save 'factory_lock': "} + esp_err_to_name(err);
            return err;
        }
    }

    if (const esp_err_t err = nvs_commit(nvs.get()); err != ESP_OK) {
        err_out = std::string{"nvs commit failed: "} + esp_err_to_name(err);
        return err;
    }

    ESP_LOGI(TAG, "Factory config updated");
    return ESP_OK;
}

std::string export_factory_json(const FactoryConfig &cfg)
{
    const JsonPtr root{cJSON_CreateObject()};
    if (!root) {
        return "{}";
    }
    cJSON_AddStringToObject(root.get(), KEY_DEVICE_ID, cfg.device_id.c_str());
    cJSON_AddStringToObject(root.get(), KEY_HW_REV, cfg.hw_rev.c_str());
    cJSON_AddBoolToObject(root.get(), KEY_FACTORY_LOCK, cfg.factory_lock);
    return dump_json(root.get());
}

std::optional<WifiCredentials> load_backup_wifi()
{
    NvsGuard nvs;
    if (nvs.open(USER_NAMESPACE, NVS_READONLY) != ESP_OK) {
        return std::nullopt;
    }
    auto ssid = read_nvs_str(nvs.get(), KEY_WIFI_SSID_BAK);
    if (ssid.empty()) {
        return std::nullopt;
    }
    auto pass = read_nvs_str(nvs.get(), KEY_WIFI_PASS_BAK);
    return WifiCredentials{.ssid = std::move(ssid), .password = std::move(pass)};
}

esp_err_t mark_wifi_verified(std::string_view ssid, std::string_view pass)
{
    if (ssid.empty()) {
        return ESP_ERR_INVALID_ARG;
    }
    NvsGuard nvs;
    if (const esp_err_t err = nvs.open(USER_NAMESPACE, NVS_READWRITE); err != ESP_OK) {
        return err;
    }
    const std::string ssid_s{ssid};
    const std::string pass_s{pass};
    if (const esp_err_t err = nvs_set_str(nvs.get(), KEY_WIFI_SSID_BAK, ssid_s.c_str());
        err != ESP_OK) {
        return err;
    }
    if (const esp_err_t err = nvs_set_str(nvs.get(), KEY_WIFI_PASS_BAK, pass_s.c_str());
        err != ESP_OK) {
        return err;
    }
    return nvs_commit(nvs.get());
}

} // namespace ConfigStore
