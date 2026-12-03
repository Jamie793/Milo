#pragma once

#include "core/ble/ble_service.hpp"

#include <atomic>
#include <string>

namespace Milo::Core::Ble {

/// Android BLE GATT JNI 后端（对接 android/app/src/main/java/com/milo/app/BleBridge.kt）
class AndroidBleBackend final : public IBleTransport {
public:
    void set_scan_callback(ScanCallback cb) override { on_scan_ = std::move(cb); }
    void set_notify_callback(NotifyCallback cb) override { on_notify_ = std::move(cb); }
    void set_status_callback(StatusCallback cb) override { on_status_ = std::move(cb); }

    [[nodiscard]] bool start_scan() override;
    void stop_scan() override;
    [[nodiscard]] bool connect(std::string_view device_id) override;
    void disconnect() override;
    [[nodiscard]] uint16_t current_mtu() const noexcept override { return mtu_.load(); }
    [[nodiscard]] std::string read_dev_info_json() override;
    [[nodiscard]] bool write_chunk(std::span<const uint8_t> chunk) override;

    // 供 BleBridge.kt JNI 回调投递事件
    void on_jni_scan_result(const std::vector<ScanDevice> &devices);
    void on_jni_notify_chunk(std::span<const uint8_t> bytes);
    void on_jni_connection_changed(bool connected, uint16_t mtu);

    [[nodiscard]] static std::string app_files_dir();

private:
    ScanCallback on_scan_;
    NotifyCallback on_notify_;
    StatusCallback on_status_;
    std::atomic<uint16_t> mtu_{MIN_ATT_MTU};
};

} // namespace Milo::Core::Ble
