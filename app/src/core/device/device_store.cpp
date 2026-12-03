#include "core/device/device_store.hpp"

namespace Milo::Core::Device {

bool DeviceStore::connect(std::string_view remote_id, std::string_view adv_name)
{
    last_error_.clear();
    if (!service_) {
        last_error_ = "device service unavailable";
        return false;
    }
    const auto info = service_->connect_and_read_info(remote_id);
    if (!info) {
        last_error_ = "connect failed";
        return false;
    }
    const auto cfg = service_->fetch_config(last_error_);
    if (!cfg) {
        return false;
    }
    state_.is_connected = true;
    state_.remote_id = std::string{remote_id};
    state_.adv_name = std::string{adv_name};
    state_.info = *info;
    state_.config = *cfg;
    return true;
}

void DeviceStore::disconnect()
{
    if (service_) {
        service_->disconnect();
    }
    state_ = DeviceState{};
}

bool DeviceStore::refresh_config()
{
    last_error_.clear();
    if (!service_) {
        return false;
    }
    const auto cfg = service_->fetch_config(last_error_);
    if (!cfg) {
        return false;
    }
    state_.config = *cfg;
    return true;
}

bool DeviceStore::scan_wifi()
{
    last_error_.clear();
    if (!service_) {
        return false;
    }
    state_.scanned_wifi = service_->scan_wifi(last_error_);
    return last_error_.empty();
}

bool DeviceStore::save_diff(const MiloRuntimeConfig &draft, bool reboot)
{
    last_error_.clear();
    if (!service_) {
        return false;
    }
    const std::string patch = build_diff_patch_json(draft, state_.config);
    if (patch == "{}") {
        return true;
    }
    if (!service_->save_config_patch(patch, reboot, last_error_)) {
        return false;
    }
    if (reboot) {
        disconnect();
        return true;
    }
    return refresh_config();
}

bool DeviceStore::reset_config(bool reboot)
{
    last_error_.clear();
    if (!service_) {
        return false;
    }
    if (!service_->reset_config(reboot, last_error_)) {
        return false;
    }
    if (reboot) {
        disconnect();
        return true;
    }
    return refresh_config();
}

#ifdef MILO_FACTORY_MODE
std::optional<FactoryConfig> DeviceStore::load_factory(std::string_view factory_key)
{
    last_error_.clear();
    if (!service_) {
        return std::nullopt;
    }
    return service_->fetch_factory(factory_key, last_error_);
}

bool DeviceStore::save_factory(std::string_view factory_key,
                               const FactoryConfig &cfg,
                               bool unlock,
                               bool reboot)
{
    last_error_.clear();
    if (!service_) {
        return false;
    }
    return service_->save_factory(factory_key, cfg, unlock, reboot, last_error_);
}
#endif

} // namespace Milo::Core::Device
