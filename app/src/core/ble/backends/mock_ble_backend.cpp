#include "core/ble/backends/mock_ble_backend.hpp"

#include <string_view>

namespace Milo::Core::Ble {

bool MockBleBackend::start_scan()
{
    if (on_scan_) {
        on_scan_({
            ScanDevice{.id = "AA:BB:CC:11:22:33", .name = "Milo-2233", .rssi = -48},
        });
    }
    return true;
}

bool MockBleBackend::connect([[maybe_unused]] std::string_view device_id)
{
    connected_ = true;
    rx_reassembler_.reset();
    if (on_status_) {
        on_status_(ConnectionStatus::Connected);
    }
    return true;
}

void MockBleBackend::disconnect()
{
    connected_ = false;
    rx_reassembler_.reset();
    if (on_status_) {
        on_status_(ConnectionStatus::Disconnected);
    }
}

std::string MockBleBackend::read_dev_info_json()
{
    return R"({"device_id":"Milo_112233","hw_rev":"v1.0","fw":"0.1.0","mac":"AA:BB:CC:11:22:33","mtu":247})";
}

bool MockBleBackend::write_chunk(std::span<const uint8_t> chunk)
{
    if (!connected_) {
        return false;
    }
    std::string err;
    const auto completed = rx_reassembler_.feed(chunk, err);
    if (!err.empty()) {
        emit_notify_json(R"({"ok":false,"error":"frame error"})");
        return true;
    }
    if (!completed) {
        return true;
    }

    const std::string_view msg = *completed;
    if (msg.find("\"get_config\"") != std::string_view::npos) {
        emit_notify_json(
            R"({"ok":true,"cmd":"get_config","config":{"provisioned":true,"wifi_ssid":"MiloHome","wifi_pass_set":true,"use_astrbot":true,"ab_ws_url":"ws://192.168.1.10:8765","ab_token_set":true,"stt_base_url":"https://api.xiaomimimo.com/v1","stt_api_key_set":true,"stt_model":"mimo-v2.5-asr","tts_base_url":"https://api.xiaomimimo.com/v1","tts_api_key_set":true,"tts_model":"mimo-v2.5-tts","tts_voice":"冰糖","tts_voice_prompt":"语气温柔活泼，语速自然","tts_optimize_text_preview":false,"spk_volume":85,"spk_gain":1.8}})");
    } else if (msg.find("\"scan_wifi\"") != std::string_view::npos) {
        emit_notify_json(
            R"({"ok":true,"cmd":"scan_wifi","aps":[{"ssid":"MiloHome","rssi":-45,"auth":true},{"ssid":"GuestWiFi","rssi":-68,"auth":false}]})");
    } else if (msg.find("\"set_config\"") != std::string_view::npos) {
        emit_notify_json(R"({"ok":true,"cmd":"set_config","rebooting":true})");
    } else if (msg.find("\"reset_config\"") != std::string_view::npos) {
        emit_notify_json(R"({"ok":true,"cmd":"reset_config","rebooting":true})");
    } else if (msg.find("\"reboot\"") != std::string_view::npos) {
        emit_notify_json(R"({"ok":true,"cmd":"reboot","rebooting":true})");
    }
#ifdef MILO_FACTORY_MODE
    else if (msg.find("\"get_factory\"") != std::string_view::npos) {
        emit_notify_json(
            R"({"ok":true,"cmd":"get_factory","factory":{"device_id":"Milo_112233","hw_rev":"v1.0","factory_lock":false}})");
    } else if (msg.find("\"set_factory\"") != std::string_view::npos) {
        emit_notify_json(R"({"ok":true,"cmd":"set_factory","rebooting":false})");
    }
#endif
    else {
        emit_notify_json(R"({"ok":false,"error":"unknown command"})");
    }
    return true;
}

void MockBleBackend::emit_notify_json(std::string_view json)
{
    if (!on_notify_) {
        return;
    }
    const auto frames = encode_frames(json, tx_seq_++, current_mtu());
    for (const auto &pkt : frames) {
        on_notify_(pkt);
    }
}

} // namespace Milo::Core::Ble
