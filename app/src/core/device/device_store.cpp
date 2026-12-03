#include "core/device/device_store.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <utility>

namespace Milo::Core::Device {

namespace {

constexpr size_t MAX_SAVED_DEVICES = 10;

[[nodiscard]] std::string sanitize_field(std::string_view input)
{
    std::string out;
    out.reserve(input.size());
    for (char c : input) {
        if (c == '\t' || c == '\r' || c == '\n') {
            out.push_back(' ');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

} // namespace

DeviceStore::DeviceStore(std::shared_ptr<DeviceService> service, std::string storage_path)
    : service_(std::move(service))
    , storage_path_(std::move(storage_path))
{
    load_saved_devices();
}

void DeviceStore::load_saved_devices()
{
    saved_devices_.clear();
    if (storage_path_.empty()) {
        return;
    }
    std::ifstream ifs(storage_path_);
    if (!ifs.is_open()) {
        return;
    }
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty()) {
            continue;
        }
        const size_t t1 = line.find('\t');
        if (t1 == std::string::npos) {
            continue;
        }
        const size_t t2 = line.find('\t', t1 + 1);
        SavedDevice dev{};
        dev.id = line.substr(0, t1);
        if (t2 == std::string::npos) {
            dev.name = line.substr(t1 + 1);
        } else {
            dev.name = line.substr(t1 + 1, t2 - t1 - 1);
            dev.device_id = line.substr(t2 + 1);
        }
        if (!dev.id.empty()) {
            saved_devices_.push_back(std::move(dev));
            if (saved_devices_.size() >= MAX_SAVED_DEVICES) {
                break;
            }
        }
    }
}

void DeviceStore::persist_saved_devices() const
{
    if (storage_path_.empty()) {
        return;
    }
    std::error_code ec;
    const std::filesystem::path path(storage_path_);
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::ofstream ofs(storage_path_, std::ios::trunc);
    if (!ofs.is_open()) {
        return;
    }
    for (const auto &dev : saved_devices_) {
        ofs << sanitize_field(dev.id) << '\t'
            << sanitize_field(dev.name) << '\t'
            << sanitize_field(dev.device_id) << '\n';
    }
}

void DeviceStore::remember_device(std::string_view remote_id,
                                  std::string_view adv_name,
                                  std::string_view device_id)
{
    if (remote_id.empty()) {
        return;
    }
    saved_devices_.erase(
        std::remove_if(saved_devices_.begin(), saved_devices_.end(),
                       [remote_id](const SavedDevice &d) { return d.id == remote_id; }),
        saved_devices_.end());
    saved_devices_.insert(saved_devices_.begin(),
                          SavedDevice{
                              .id = std::string{remote_id},
                              .name = adv_name.empty() ? std::string{"Milo"} : std::string{adv_name},
                              .device_id = std::string{device_id},
                          });
    if (saved_devices_.size() > MAX_SAVED_DEVICES) {
        saved_devices_.resize(MAX_SAVED_DEVICES);
    }
    persist_saved_devices();
}

void DeviceStore::remove_saved_device(std::string_view remote_id)
{
    const size_t before = saved_devices_.size();
    saved_devices_.erase(
        std::remove_if(saved_devices_.begin(), saved_devices_.end(),
                       [remote_id](const SavedDevice &d) { return d.id == remote_id; }),
        saved_devices_.end());
    if (saved_devices_.size() != before) {
        persist_saved_devices();
    }
}

bool DeviceStore::connect(std::string_view remote_id, std::string_view adv_name)
{
    last_error_.clear();
    if (!service_) {
        last_error_ = "蓝牙服务未就绪";
        return false;
    }
    const auto info = service_->connect_and_read_info(remote_id);
    if (!info) {
        last_error_ = "连接失败：请长按设备 BOOT 键 1 秒（听到提示音）进入蓝牙配网模式后重试。";
        return false;
    }
    const auto cfg = service_->fetch_config(last_error_);
    if (!cfg) {
        if (last_error_.empty()) {
            last_error_ = "读取设备配置失败，请确认设备处于蓝牙配网模式后重试。";
        }
        return false;
    }
    state_.is_connected = true;
    state_.remote_id = std::string{remote_id};
    state_.adv_name = std::string{adv_name};
    state_.info = *info;
    state_.config = *cfg;
    remember_device(remote_id, adv_name, info->device_id);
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
        if (!reboot) {
            return true;
        }
        if (!service_->reboot(last_error_)) {
            return false;
        }
        disconnect();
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
