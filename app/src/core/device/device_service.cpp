#include "core/device/device_service.hpp"

#include <chrono>
#include <sstream>

namespace Milo::Core::Device {

DeviceService::DeviceService(std::shared_ptr<Ble::BleService> ble)
    : ble_(std::move(ble))
{
    if (ble_) {
        ble_->set_message_callback([this](std::string_view json) {
            {
                std::lock_guard<std::mutex> lock(resp_mtx_);
                last_response_ = std::string{json};
                response_ready_ = true;
            }
            resp_cv_.notify_one();
        });
    }
}

std::optional<DeviceInfo> DeviceService::connect_and_read_info(std::string_view remote_id)
{
    if (!ble_ || !ble_->connect(remote_id)) {
        return std::nullopt;
    }
    return parse_device_info_json(ble_->read_dev_info_json());
}

void DeviceService::disconnect()
{
    if (ble_) {
        ble_->disconnect();
    }
}

std::optional<std::string> DeviceService::call_rpc_raw(std::string_view request_json,
                                                       int timeout_ms,
                                                       std::string &err_out)
{
    std::lock_guard<std::mutex> serial_lock(rpc_mtx_);
    err_out.clear();

    {
        std::lock_guard<std::mutex> lock(resp_mtx_);
        last_response_.clear();
        response_ready_ = false;
    }

    if (!ble_ || !ble_->send_json(request_json)) {
        err_out = "BLE 发送失败，请确认蓝牙连接正常";
        return std::nullopt;
    }

    std::string resp;
    {
        std::unique_lock<std::mutex> lock(resp_mtx_);
        const bool got = resp_cv_.wait_for(
            lock, std::chrono::milliseconds(timeout_ms), [this]() { return response_ready_; });
        if (!got || last_response_.empty()) {
            err_out = "等待米诺响应超时";
            return std::nullopt;
        }
        resp = last_response_;
    }

    if (resp.find("\"ok\":true") == std::string::npos) {
        err_out = resp;
        return std::nullopt;
    }
    return resp;
}

std::optional<MiloRuntimeConfig> DeviceService::fetch_config(std::string &err_out)
{
    const auto resp = call_rpc_raw(R"({"cmd":"get_config"})", Ble::DEFAULT_RPC_TIMEOUT_MS, err_out);
    if (!resp) {
        return std::nullopt;
    }
    return parse_masked_config_json(*resp);
}

std::vector<WifiAp> DeviceService::scan_wifi(std::string &err_out)
{
    const auto resp = call_rpc_raw(
        R"({"cmd":"scan_wifi"})", Ble::WIFI_SCAN_RPC_TIMEOUT_MS, err_out);
    if (!resp) {
        return {};
    }
    return parse_wifi_aps_json(*resp);
}

bool DeviceService::save_config_patch(std::string_view patch_json,
                                      bool reboot,
                                      std::string &err_out)
{
    std::ostringstream oss;
    oss << R"({"cmd":"set_config","reboot":)" << (reboot ? "true" : "false")
        << R"(,"config":)" << patch_json << '}';
    return call_rpc_raw(oss.str(), Ble::DEFAULT_RPC_TIMEOUT_MS, err_out).has_value();
}

bool DeviceService::reset_config(bool reboot, std::string &err_out)
{
    std::ostringstream oss;
    oss << R"({"cmd":"reset_config","reboot":)" << (reboot ? "true" : "false") << '}';
    return call_rpc_raw(oss.str(), Ble::DEFAULT_RPC_TIMEOUT_MS, err_out).has_value();
}

bool DeviceService::reboot(std::string &err_out)
{
    return call_rpc_raw(R"({"cmd":"reboot"})", Ble::DEFAULT_RPC_TIMEOUT_MS, err_out).has_value();
}

#ifdef MILO_FACTORY_MODE
std::optional<FactoryConfig> DeviceService::fetch_factory(std::string_view factory_key,
                                                          std::string &err_out)
{
    std::ostringstream oss;
    oss << R"({"cmd":"get_factory","factory_key":")" << json_escape(factory_key) << R"("})";
    const auto resp = call_rpc_raw(oss.str(), Ble::DEFAULT_RPC_TIMEOUT_MS, err_out);
    if (!resp) {
        return std::nullopt;
    }
    return parse_factory_json(*resp);
}

bool DeviceService::save_factory(std::string_view factory_key,
                                 const FactoryConfig &cfg,
                                 bool unlock,
                                 bool reboot,
                                 std::string &err_out)
{
    std::ostringstream oss;
    oss << R"({"cmd":"set_factory","factory_key":")" << json_escape(factory_key)
        << R"(","unlock":)" << (unlock ? "true" : "false")
        << R"(,"reboot":)" << (reboot ? "true" : "false")
        << R"(,"factory":{"device_id":")" << json_escape(cfg.device_id)
        << R"(","hw_rev":")" << json_escape(cfg.hw_rev)
        << R"(","factory_lock":)" << (cfg.factory_lock ? "true" : "false") << "}}";
    return call_rpc_raw(oss.str(), Ble::DEFAULT_RPC_TIMEOUT_MS, err_out).has_value();
}
#endif

} // namespace Milo::Core::Device
