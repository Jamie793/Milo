#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include "core/device/device_service.hpp"
#include "core/udf/view_model.hpp"
#include "features/config/config_contract.hpp"

namespace UI::Features::Config {

class ConfigViewModel final : public Core::Udf::ViewModel<ConfigState, ConfigIntent, ConfigEffect> {
public:
    explicit ConfigViewModel(const Core::Device::DeviceService &service) noexcept;

    void dispatch(const ConfigIntent &intent) override;

private:
    void handle_init(const InitConfig &cmd);
    void handle_start_wifi_scan();
    void handle_poll_wifi_scan();
    void handle_save();
    void handle_confirm_reset();

    static void wifi_scan_task(void *arg);

    const Core::Device::DeviceService &service_;

    std::atomic<bool> scanning_wifi_{false};
    std::atomic<bool> scan_result_ready_{false};
    std::mutex scan_mutex_;
    bool scan_ok_ = false;
    std::string scan_error_;
    std::vector<Core::Device::WifiAp> pending_aps_;
};

} // namespace UI::Features::Config
