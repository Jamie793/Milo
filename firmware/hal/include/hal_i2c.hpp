#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "hal_types.hpp"

namespace HAL {

struct I2cMasterConfig {
    int port = 0;
    PinId sda_pin = PIN_NONE;
    PinId scl_pin = PIN_NONE;
    uint8_t device_addr = 0;
    uint32_t clk_hz = 400'000;
    bool enable_internal_pullup = true;
};

/**
 * @brief Platform-agnostic RAII interface for an I2C master bus + single 7-bit target device.
 */
class I2cMaster {
public:
    I2cMaster();
    ~I2cMaster();

    I2cMaster(const I2cMaster &) = delete;
    I2cMaster &operator=(const I2cMaster &) = delete;
    I2cMaster(I2cMaster &&other) noexcept;
    I2cMaster &operator=(I2cMaster &&other) noexcept;

    [[nodiscard]] Status init(const I2cMasterConfig &config);
    void deinit() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept;

    [[nodiscard]] Status write_read(std::span<const uint8_t> tx_data,
                                    std::span<uint8_t> rx_data,
                                    int timeout_ms = 50) noexcept;

    [[nodiscard]] Status write(std::span<const uint8_t> tx_data, int timeout_ms = 50) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace HAL
