#pragma once

#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/ble/ble_config.hpp"
#include "core/ble/ble_service.hpp"
#include "core/device/device_config.hpp"
#include "core/device/device_model.hpp"

namespace Milo::Core::Device {

class DeviceService {
public:
    explicit DeviceService(std::shared_ptr<Ble::BleService> ble);

    [[nodiscard]] std::optional<DeviceInfo> connect_and_read_info(std::string_view remote_id);
    void disconnect();

    [[nodiscard]] std::optional<MiloRuntimeConfig> fetch_config(std::string &err_out);
    [[nodiscard]] std::vector<WifiAp> scan_wifi(std::string &err_out);
    [[nodiscard]] bool save_config_patch(std::string_view patch_json,
                                         bool reboot,
                                         std::string &err_out);
    [[nodiscard]] bool reset_config(bool reboot, std::string &err_out);
    [[nodiscard]] bool reboot(std::string &err_out);

#ifdef MILO_FACTORY_MODE
    [[nodiscard]] std::optional<FactoryConfig> fetch_factory(std::string_view factory_key,
                                                             std::string &err_out);
    [[nodiscard]] bool save_factory(std::string_view factory_key,
                                    const FactoryConfig &cfg,
                                    bool unlock,
                                    bool reboot,
                                    std::string &err_out);
#endif

private:
    [[nodiscard]] std::optional<std::string> call_rpc_raw(std::string_view request_json,
                                                          int timeout_ms,
                                                          std::string &err_out);

    std::shared_ptr<Ble::BleService> ble_;
    std::mutex rpc_mtx_;
    std::mutex resp_mtx_;
    std::condition_variable resp_cv_;
    bool response_ready_ = false;
    std::string last_response_;
};

} // namespace Milo::Core::Device
