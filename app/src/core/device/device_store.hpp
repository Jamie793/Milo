#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "core/device/device_model.hpp"
#include "core/device/device_service.hpp"

namespace Milo::Core::Device {

/// 等价于 Flutter 的 DeviceNotifier，通过 HuxerUI Environment 注入 UI 层
class DeviceStore {
public:
    explicit DeviceStore(std::shared_ptr<DeviceService> service)
        : service_(std::move(service))
    {
    }

    [[nodiscard]] const DeviceState &state() const noexcept { return state_; }
    [[nodiscard]] const std::string &last_error() const noexcept { return last_error_; }

    [[nodiscard]] bool connect(std::string_view remote_id, std::string_view adv_name);
    void disconnect();
    [[nodiscard]] bool refresh_config();
    [[nodiscard]] bool scan_wifi();
    [[nodiscard]] bool save_diff(const MiloRuntimeConfig &draft, bool reboot);
    [[nodiscard]] bool reset_config(bool reboot);

#ifdef MILO_FACTORY_MODE
    [[nodiscard]] std::optional<FactoryConfig> load_factory(std::string_view factory_key);
    [[nodiscard]] bool save_factory(std::string_view factory_key,
                                    const FactoryConfig &cfg,
                                    bool unlock,
                                    bool reboot);
#endif

private:
    std::shared_ptr<DeviceService> service_;
    DeviceState state_;
    std::string last_error_;
};

/// HuxerUI Environment 包装器
struct AppEnvironment {
    std::shared_ptr<Ble::BleService> ble;
    std::shared_ptr<DeviceStore> device_store;

    bool operator==(const AppEnvironment &) const = default;
    static AppEnvironment Default() { return {}; }
};

} // namespace Milo::Core::Device
