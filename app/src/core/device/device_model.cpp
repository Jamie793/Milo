#include "core/device/device_model.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <sstream>

namespace Milo::Core::Device {

namespace {

[[nodiscard]] std::optional<size_t> find_key_value_pos(std::string_view json,
                                                       std::string_view key)
{
    const std::string needle = "\"" + std::string{key} + "\"";
    const size_t key_pos = json.find(needle);
    if (key_pos == std::string_view::npos) {
        return std::nullopt;
    }
    const size_t colon = json.find(':', key_pos + needle.size());
    if (colon == std::string_view::npos) {
        return std::nullopt;
    }
    size_t pos = colon + 1;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\n')) {
        ++pos;
    }
    if (pos >= json.size()) {
        return std::nullopt;
    }
    return pos;
}

[[nodiscard]] std::string extract_string(std::string_view json,
                                         std::string_view key,
                                         std::string_view fallback = "")
{
    const auto pos = find_key_value_pos(json, key);
    if (!pos || json[*pos] != '"') {
        return std::string{fallback};
    }
    std::string out;
    size_t i = *pos + 1;
    while (i < json.size()) {
        const char ch = json[i++];
        if (ch == '\\' && i < json.size()) {
            const char esc = json[i++];
            switch (esc) {
            case '"':
            case '\\':
            case '/':
                out.push_back(esc);
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            default:
                out.push_back(esc);
                break;
            }
            continue;
        }
        if (ch == '"') {
            break;
        }
        out.push_back(ch);
    }
    return out;
}

[[nodiscard]] bool extract_bool(std::string_view json, std::string_view key, bool fallback = false)
{
    const auto pos = find_key_value_pos(json, key);
    if (!pos) {
        return fallback;
    }
    if (json.substr(*pos).starts_with("true")) {
        return true;
    }
    if (json.substr(*pos).starts_with("false")) {
        return false;
    }
    return fallback;
}

[[nodiscard]] double extract_number(std::string_view json,
                                    std::string_view key,
                                    double fallback = 0.0)
{
    const auto pos = find_key_value_pos(json, key);
    if (!pos) {
        return fallback;
    }
    const std::string tail{json.substr(*pos)};
    char *endptr = nullptr;
    const double val = std::strtod(tail.c_str(), &endptr);
    if (endptr == tail.c_str()) {
        return fallback;
    }
    return val;
}

} // namespace

std::string json_escape(std::string_view input)
{
    std::string out;
    out.reserve(input.size() + 8);
    for (const char ch : input) {
        switch (ch) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            out.push_back(ch);
            break;
        }
    }
    return out;
}

DeviceInfo parse_device_info_json(std::string_view json)
{
    DeviceInfo info{};
    info.device_id = extract_string(json, "device_id");
    info.hw_rev = extract_string(json, "hw_rev");
    info.fw = extract_string(json, "fw");
    info.mac = extract_string(json, "mac");
    info.mtu = static_cast<int>(std::lround(extract_number(json, "mtu", 23.0)));
    return info;
}

MiloRuntimeConfig parse_masked_config_json(std::string_view json)
{
    MiloRuntimeConfig cfg{};
    cfg.provisioned = extract_bool(json, "provisioned", false);
    cfg.wifi_ssid = extract_string(json, "wifi_ssid");
    cfg.wifi_pass = extract_string(json, "wifi_pass");
    cfg.wifi_pass_set = extract_bool(json, "wifi_pass_set", !cfg.wifi_pass.empty());

    cfg.use_astrbot = extract_bool(json, "use_astrbot", false);
    cfg.ab_ws_url = extract_string(json, "ab_ws_url");
    cfg.ab_token = extract_string(json, "ab_token");
    cfg.ab_token_set = extract_bool(json, "ab_token_set", !cfg.ab_token.empty());

    cfg.stt_base_url = extract_string(json, "stt_base_url");
    cfg.stt_api_key = extract_string(json, "stt_api_key");
    cfg.stt_api_key_set = extract_bool(json, "stt_api_key_set", !cfg.stt_api_key.empty());
    cfg.stt_model = extract_string(json, "stt_model");

    cfg.tts_base_url = extract_string(json, "tts_base_url");
    cfg.tts_api_key = extract_string(json, "tts_api_key");
    cfg.tts_api_key_set = extract_bool(json, "tts_api_key_set", !cfg.tts_api_key.empty());
    cfg.tts_model = extract_string(json, "tts_model");
    cfg.tts_voice_prompt = extract_string(json, "tts_voice_prompt");
    cfg.tts_voice = extract_string(json, "tts_voice");
    cfg.tts_optimize_text_preview = extract_bool(json, "tts_optimize_text_preview", false);

    cfg.llm_base_url = extract_string(json, "llm_base_url");
    cfg.llm_api_key = extract_string(json, "llm_api_key");
    cfg.llm_api_key_set = extract_bool(json, "llm_api_key_set", !cfg.llm_api_key.empty());
    cfg.llm_model = extract_string(json, "llm_model");

    cfg.spk_volume = std::clamp(
        static_cast<int>(std::lround(extract_number(json, "spk_volume", 100.0))), 0, 100);
    cfg.spk_gain = std::clamp(extract_number(json, "spk_gain", 1.8), 0.5, 3.0);
    return cfg;
}

std::vector<WifiAp> parse_wifi_aps_json(std::string_view json)
{
    std::vector<WifiAp> aps;
    const auto arr_pos = find_key_value_pos(json, "aps");
    if (!arr_pos || json[*arr_pos] != '[') {
        return aps;
    }

    size_t cursor = *arr_pos + 1;
    while (cursor < json.size()) {
        const size_t obj_start = json.find('{', cursor);
        if (obj_start == std::string_view::npos) {
            break;
        }
        const size_t obj_end = json.find('}', obj_start);
        if (obj_end == std::string_view::npos) {
            break;
        }
        const std::string_view item = json.substr(obj_start, obj_end - obj_start + 1);
        WifiAp ap{};
        ap.ssid = extract_string(item, "ssid");
        ap.rssi = static_cast<int>(std::lround(extract_number(item, "rssi", -100.0)));
        ap.auth = extract_bool(item, "auth", true);
        if (!ap.ssid.empty()) {
            aps.push_back(std::move(ap));
        }
        cursor = obj_end + 1;
    }
    return aps;
}

std::string build_diff_patch_json(const MiloRuntimeConfig &draft,
                                  const MiloRuntimeConfig &baseline)
{
    std::ostringstream oss;
    oss << '{';
    bool first = true;

    auto append_comma = [&]() {
        if (!first) {
            oss << ',';
        }
        first = false;
    };

    auto put_str = [&](std::string_view key, const std::string &cur, const std::string &base) {
        if (cur != base) {
            append_comma();
            oss << '"' << key << "\":\"" << json_escape(cur) << '"';
        }
    };

    auto put_secret = [&](std::string_view key, const std::string &cur, const std::string &base) {
        if (!cur.empty() && cur != base) {
            append_comma();
            oss << '"' << key << "\":\"" << json_escape(cur) << '"';
        }
    };

    put_str("wifi_ssid", draft.wifi_ssid, baseline.wifi_ssid);
    put_secret("wifi_pass", draft.wifi_pass, baseline.wifi_pass);

    if (draft.use_astrbot != baseline.use_astrbot) {
        append_comma();
        oss << "\"use_astrbot\":" << (draft.use_astrbot ? "true" : "false");
    }
    put_str("ab_ws_url", draft.ab_ws_url, baseline.ab_ws_url);
    put_secret("ab_token", draft.ab_token, baseline.ab_token);

    put_str("stt_base_url", draft.stt_base_url, baseline.stt_base_url);
    put_secret("stt_api_key", draft.stt_api_key, baseline.stt_api_key);
    put_str("stt_model", draft.stt_model, baseline.stt_model);

    put_str("tts_base_url", draft.tts_base_url, baseline.tts_base_url);
    put_secret("tts_api_key", draft.tts_api_key, baseline.tts_api_key);
    put_str("tts_model", draft.tts_model, baseline.tts_model);
    put_str("tts_voice_prompt", draft.tts_voice_prompt, baseline.tts_voice_prompt);
    put_str("tts_voice", draft.tts_voice, baseline.tts_voice);
    if (draft.tts_optimize_text_preview != baseline.tts_optimize_text_preview) {
        append_comma();
        oss << "\"tts_optimize_text_preview\":"
            << (draft.tts_optimize_text_preview ? "true" : "false");
    }

    put_str("llm_base_url", draft.llm_base_url, baseline.llm_base_url);
    put_secret("llm_api_key", draft.llm_api_key, baseline.llm_api_key);
    put_str("llm_model", draft.llm_model, baseline.llm_model);

    if (draft.spk_volume != baseline.spk_volume) {
        append_comma();
        oss << "\"spk_volume\":" << std::clamp(draft.spk_volume, 0, 100);
    }
    if (std::fabs(draft.spk_gain - baseline.spk_gain) >= 0.01) {
        append_comma();
        char num[16]{};
        std::snprintf(num, sizeof(num), "%.2f", std::clamp(draft.spk_gain, 0.5, 3.0));
        oss << "\"spk_gain\":" << num;
    }

    oss << '}';
    return oss.str();
}

#ifdef MILO_FACTORY_MODE
FactoryConfig parse_factory_json(std::string_view json)
{
    FactoryConfig cfg{};
    cfg.device_id = extract_string(json, "device_id");
    cfg.hw_rev = extract_string(json, "hw_rev", "v1.0");
    cfg.factory_lock = extract_bool(json, "factory_lock", false);
    return cfg;
}
#endif

} // namespace Milo::Core::Device
