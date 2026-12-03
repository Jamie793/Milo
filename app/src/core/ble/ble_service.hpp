#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/ble/ble_config.hpp"
#include "core/ble/ble_framer.hpp"
#include "core/ble/ble_model.hpp"

namespace Milo::Core::Ble {

/**
 * @brief Platform-independent BLE GATT transport abstraction.
 *        Implemented by Android JNI backend on Android and MockBleBackend on desktop/tests.
 */
class IBleTransport {
public:
    using ScanCallback = std::function<void(const std::vector<ScanDevice> &)>;
    using NotifyCallback = std::function<void(std::span<const uint8_t>)>;
    using StatusCallback = std::function<void(ConnectionStatus)>;

    virtual ~IBleTransport() = default;

    virtual void set_scan_callback(ScanCallback cb) = 0;
    virtual void set_notify_callback(NotifyCallback cb) = 0;
    virtual void set_status_callback(StatusCallback cb) = 0;

    [[nodiscard]] virtual bool start_scan() = 0;
    virtual void stop_scan() = 0;
    [[nodiscard]] virtual bool connect(std::string_view device_id) = 0;
    virtual void disconnect() = 0;
    [[nodiscard]] virtual uint16_t current_mtu() const noexcept = 0;
    [[nodiscard]] virtual std::string read_dev_info_json() = 0;
    [[nodiscard]] virtual bool write_chunk(std::span<const uint8_t> chunk) = 0;
};

/**
 * @brief High-level BLE framing & JSON messaging service injected into DeviceService.
 */
class BleService {
public:
    using JsonMessageCallback = std::function<void(std::string_view json)>;

    explicit BleService(std::shared_ptr<IBleTransport> transport)
        : transport_(std::move(transport))
    {
        if (transport_) {
            transport_->set_notify_callback([this](std::span<const uint8_t> chunk) {
                std::string err;
                if (auto full = reassembler_.feed(chunk, err); full && on_message_) {
                    on_message_(*full);
                }
            });
        }
    }

    void set_scan_callback(IBleTransport::ScanCallback cb)
    {
        if (transport_) {
            transport_->set_scan_callback(std::move(cb));
        }
    }

    void set_status_callback(IBleTransport::StatusCallback cb)
    {
        if (transport_) {
            transport_->set_status_callback(std::move(cb));
        }
    }

    void set_message_callback(JsonMessageCallback cb) { on_message_ = std::move(cb); }

    [[nodiscard]] bool start_scan() { return transport_ && transport_->start_scan(); }
    void stop_scan()
    {
        if (transport_) {
            transport_->stop_scan();
        }
    }

    [[nodiscard]] bool connect(std::string_view device_id)
    {
        reassembler_.reset();
        return transport_ && transport_->connect(device_id);
    }

    void disconnect()
    {
        reassembler_.reset();
        if (transport_) {
            transport_->disconnect();
        }
    }

    [[nodiscard]] std::string read_dev_info_json()
    {
        return transport_ ? transport_->read_dev_info_json() : "{}";
    }

    [[nodiscard]] bool send_json(std::string_view json_payload)
    {
        if (!transport_) {
            return false;
        }
        const auto frames = encode_frames(json_payload, tx_seq_++, transport_->current_mtu());
        if (frames.empty()) {
            return false;
        }
        for (const auto &pkt : frames) {
            if (!transport_->write_chunk(pkt)) {
                return false;
            }
        }
        return true;
    }

private:
    std::shared_ptr<IBleTransport> transport_;
    FrameReassembler reassembler_;
    JsonMessageCallback on_message_;
    uint8_t tx_seq_ = 0;
};

} // namespace Milo::Core::Ble
