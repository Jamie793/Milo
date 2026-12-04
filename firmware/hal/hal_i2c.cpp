#include "hal_i2c.hpp"

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_log.h"

namespace HAL {

namespace {

constexpr const char *TAG = "HAL_I2C";

[[nodiscard]] Status from_esp_err(esp_err_t err) noexcept
{
    switch (err) {
    case ESP_OK:
        return Status::Ok;
    case ESP_ERR_INVALID_ARG:
        return Status::InvalidArg;
    case ESP_ERR_INVALID_STATE:
        return Status::InvalidState;
    case ESP_ERR_NO_MEM:
        return Status::NoMem;
    case ESP_ERR_TIMEOUT:
        return Status::Timeout;
    default:
        return Status::IoError;
    }
}

} // namespace

struct I2cMaster::Impl {
    i2c_master_bus_handle_t bus = nullptr;
    i2c_master_dev_handle_t dev = nullptr;
};

I2cMaster::I2cMaster()
    : impl_(std::make_unique<Impl>())
{
}

I2cMaster::~I2cMaster()
{
    deinit();
}

I2cMaster::I2cMaster(I2cMaster &&other) noexcept = default;
I2cMaster &I2cMaster::operator=(I2cMaster &&other) noexcept = default;

Status I2cMaster::init(const I2cMasterConfig &config)
{
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    deinit();

    if (config.sda_pin < 0 || config.scl_pin < 0 || config.device_addr == 0) {
        return Status::InvalidArg;
    }

    i2c_master_bus_config_t bus_cfg{};
    bus_cfg.i2c_port = static_cast<i2c_port_num_t>(config.port);
    bus_cfg.sda_io_num = static_cast<gpio_num_t>(config.sda_pin);
    bus_cfg.scl_io_num = static_cast<gpio_num_t>(config.scl_pin);
    bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_cfg.glitch_ignore_cnt = 7;
    bus_cfg.flags.enable_internal_pullup = config.enable_internal_pullup ? 1U : 0U;

    if (const esp_err_t err = i2c_new_master_bus(&bus_cfg, &impl_->bus); err != ESP_OK) {
        ESP_LOGE(TAG, "i2c_new_master_bus failed: %s", esp_err_to_name(err));
        deinit();
        return from_esp_err(err);
    }

    i2c_device_config_t dev_cfg{};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = config.device_addr;
    dev_cfg.scl_speed_hz = config.clk_hz;

    if (const esp_err_t err = i2c_master_bus_add_device(impl_->bus, &dev_cfg, &impl_->dev);
        err != ESP_OK) {
        ESP_LOGE(TAG, "i2c_master_bus_add_device failed: %s", esp_err_to_name(err));
        deinit();
        return from_esp_err(err);
    }

    return Status::Ok;
}

void I2cMaster::deinit() noexcept
{
    if (!impl_) {
        return;
    }
    if (impl_->dev != nullptr) {
        (void)i2c_master_bus_rm_device(impl_->dev);
        impl_->dev = nullptr;
    }
    if (impl_->bus != nullptr) {
        (void)i2c_del_master_bus(impl_->bus);
        impl_->bus = nullptr;
    }
}

bool I2cMaster::is_initialized() const noexcept
{
    return impl_ && impl_->dev != nullptr;
}

Status I2cMaster::write_read(std::span<const uint8_t> tx_data,
                             std::span<uint8_t> rx_data,
                             int timeout_ms) noexcept
{
    if (!is_initialized()) {
        return Status::InvalidState;
    }
    if (tx_data.empty() || rx_data.empty()) {
        return Status::InvalidArg;
    }
    return from_esp_err(i2c_master_transmit_receive(
        impl_->dev, tx_data.data(), tx_data.size(), rx_data.data(), rx_data.size(), timeout_ms));
}

Status I2cMaster::write(std::span<const uint8_t> tx_data, int timeout_ms) noexcept
{
    if (!is_initialized()) {
        return Status::InvalidState;
    }
    if (tx_data.empty()) {
        return Status::InvalidArg;
    }
    return from_esp_err(i2c_master_transmit(impl_->dev, tx_data.data(), tx_data.size(), timeout_ms));
}

} // namespace HAL
