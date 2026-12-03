#pragma once

#include "core/ble/ble_service.hpp"

#include <string>
#include <vector>

namespace Milo::Core::Ble {

/// 桌面预览与单元测试用模拟 BLE GATT 后端（完整走 4 字节分包/重组协议）
class MockBleBackend final : public IBleTransport {
public:
    void set_scan_callback(ScanCallback cb) override { on_scan_ = std::move(cb); }
    void set_notify_callback(NotifyCallback cb) override { on_notify_ = std::move(cb); }
    void set_status_callback(StatusCallback cb) override { on_status_ = std::move(cb); }

    [[nodiscard]] bool start_scan() override;
    void stop_scan() override {}
    [[nodiscard]] bool connect(std::string_view device_id) override;
    void disconnect() override;
    [[nodiscard]] uint16_t current_mtu() const noexcept override { return 247; }
    [[nodiscard]] std::string read_dev_info_json() override;
    [[nodiscard]] bool write_chunk(std::span<const uint8_t> chunk) override;

private:
    void emit_notify_json(std::string_view json);

    ScanCallback on_scan_;
    NotifyCallback on_notify_;
    StatusCallback on_status_;
    FrameReassembler rx_reassembler_;
    uint8_t tx_seq_ = 0;
    bool connected_ = false;
};

} // namespace Milo::Core::Ble
