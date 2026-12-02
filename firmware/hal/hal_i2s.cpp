#include "hal_i2s.hpp"

#include <utility>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_log.h"

namespace HAL {

namespace {

constexpr const char *TAG = "HAL_I2S";

[[nodiscard]] constexpr Status from_esp_err(esp_err_t err) noexcept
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

[[nodiscard]] constexpr gpio_num_t to_idf_gpio(PinId pin) noexcept
{
    return (pin < 0) ? GPIO_NUM_NC : static_cast<gpio_num_t>(pin);
}

[[nodiscard]] constexpr i2s_data_bit_width_t to_idf_bit_width(I2sDataWidth width) noexcept
{
    switch (width) {
    case I2sDataWidth::Bits32:
        return I2S_DATA_BIT_WIDTH_32BIT;
    case I2sDataWidth::Bits16:
    default:
        return I2S_DATA_BIT_WIDTH_16BIT;
    }
}

[[nodiscard]] i2s_std_slot_config_t make_std_slot_config(I2sDataWidth width,
                                                         I2sSlotMode mode) noexcept
{
    const i2s_slot_mode_t idf_slot_mode =
        (mode == I2sSlotMode::StereoBoth) ? I2S_SLOT_MODE_STEREO : I2S_SLOT_MODE_MONO;
    i2s_std_slot_config_t slot_cfg =
        I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(to_idf_bit_width(width), idf_slot_mode);

    switch (mode) {
    case I2sSlotMode::MonoLeft:
        slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
        break;
    case I2sSlotMode::MonoRight:
        slot_cfg.slot_mask = I2S_STD_SLOT_RIGHT;
        break;
    case I2sSlotMode::StereoBoth:
    default:
        slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
        break;
    }
    return slot_cfg;
}

} // namespace

// --- I2sRxChannel ---

struct I2sRxChannel::Impl {
    i2s_chan_handle_t handle = nullptr;
    bool enabled = false;
    uint32_t sample_rate = 0;

    ~Impl()
    {
        if (handle) {
            if (enabled) {
                i2s_channel_disable(handle);
                enabled = false;
            }
            i2s_del_channel(handle);
            handle = nullptr;
        }
    }
};

I2sRxChannel::I2sRxChannel()
    : impl_(std::make_unique<Impl>())
{
}

I2sRxChannel::~I2sRxChannel()
{
    deinit();
}

I2sRxChannel::I2sRxChannel(I2sRxChannel &&other) noexcept = default;
I2sRxChannel &I2sRxChannel::operator=(I2sRxChannel &&other) noexcept = default;

Status I2sRxChannel::init(const I2sRxConfig &config)
{
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    if (config.sample_rate == 0 || config.bclk_pin < 0 ||
        config.ws_pin < 0 || config.din_pin < 0) {
        ESP_LOGE(TAG, "Invalid I2S RX configuration");
        return Status::InvalidArg;
    }

    deinit();

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(config.port, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = config.dma_desc_num;
    chan_cfg.dma_frame_num = config.dma_frame_num;
    chan_cfg.auto_clear = true;

    if (const auto err = i2s_new_channel(&chan_cfg, nullptr, &impl_->handle); err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel (RX) failed: %s", esp_err_to_name(err));
        deinit();
        return from_esp_err(err);
    }

    i2s_std_config_t std_cfg{};
    std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(config.sample_rate);
    std_cfg.slot_cfg = make_std_slot_config(config.data_width, config.slot_mode);
    std_cfg.gpio_cfg = {
        .mclk = I2S_GPIO_UNUSED,
        .bclk = to_idf_gpio(config.bclk_pin),
        .ws = to_idf_gpio(config.ws_pin),
        .dout = I2S_GPIO_UNUSED,
        .din = to_idf_gpio(config.din_pin),
        .invert_flags = {
            .mclk_inv = false,
            .bclk_inv = false,
            .ws_inv = false,
        },
    };

    if (const auto err = i2s_channel_init_std_mode(impl_->handle, &std_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_init_std_mode (RX) failed: %s", esp_err_to_name(err));
        deinit();
        return from_esp_err(err);
    }

    if (const auto err = i2s_channel_enable(impl_->handle); err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_enable (RX) failed: %s", esp_err_to_name(err));
        deinit();
        return from_esp_err(err);
    }

    impl_->enabled = true;
    impl_->sample_rate = config.sample_rate;
    return Status::Ok;
}

void I2sRxChannel::deinit() noexcept
{
    if (!impl_) {
        return;
    }
    if (impl_->handle) {
        if (impl_->enabled) {
            i2s_channel_disable(impl_->handle);
            impl_->enabled = false;
        }
        i2s_del_channel(impl_->handle);
        impl_->handle = nullptr;
    }
    impl_->sample_rate = 0;
}

bool I2sRxChannel::is_initialized() const noexcept
{
    return impl_ && impl_->handle != nullptr && impl_->enabled;
}

uint32_t I2sRxChannel::sample_rate() const noexcept
{
    return impl_ ? impl_->sample_rate : 0;
}

Status I2sRxChannel::reconfig_clock(uint32_t sample_rate)
{
    if (!impl_ || !impl_->handle) {
        return Status::InvalidState;
    }
    if (sample_rate == 0) {
        return Status::InvalidArg;
    }
    if (sample_rate == impl_->sample_rate) {
        return Status::Ok;
    }

    if (impl_->enabled) {
        if (const auto err = i2s_channel_disable(impl_->handle); err != ESP_OK) {
            return from_esp_err(err);
        }
        impl_->enabled = false;
    }

    const i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    if (const auto err = i2s_channel_reconfig_std_clock(impl_->handle, &clk_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to reconfigure I2S RX clock to %luHz: %s",
                 static_cast<unsigned long>(sample_rate), esp_err_to_name(err));
        return from_esp_err(err);
    }
    if (const auto err = i2s_channel_enable(impl_->handle); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to re-enable I2S RX channel: %s", esp_err_to_name(err));
        return from_esp_err(err);
    }

    impl_->enabled = true;
    impl_->sample_rate = sample_rate;
    return Status::Ok;
}

Status I2sRxChannel::read(std::span<uint8_t> out_buf,
                          size_t *bytes_read,
                          uint32_t timeout_ms)
{
    if (bytes_read) {
        *bytes_read = 0;
    }
    if (!impl_ || !impl_->handle || !impl_->enabled) {
        return Status::InvalidState;
    }
    if (out_buf.empty()) {
        return Status::Ok;
    }

    size_t read_len = 0;
    const esp_err_t err = i2s_channel_read(impl_->handle,
                                           out_buf.data(),
                                           out_buf.size(),
                                           &read_len,
                                           pdMS_TO_TICKS(timeout_ms));
    if (bytes_read) {
        *bytes_read = read_len;
    }
    return from_esp_err(err);
}

// --- I2sTxChannel ---

struct I2sTxChannel::Impl {
    i2s_chan_handle_t handle = nullptr;
    bool enabled = false;
    uint32_t sample_rate = 0;
    I2sDataWidth data_width = I2sDataWidth::Bits16;
    I2sSlotMode slot_mode = I2sSlotMode::MonoLeft;

    ~Impl()
    {
        if (handle) {
            if (enabled) {
                i2s_channel_disable(handle);
                enabled = false;
            }
            i2s_del_channel(handle);
            handle = nullptr;
        }
    }
};

I2sTxChannel::I2sTxChannel()
    : impl_(std::make_unique<Impl>())
{
}

I2sTxChannel::~I2sTxChannel()
{
    deinit();
}

I2sTxChannel::I2sTxChannel(I2sTxChannel &&other) noexcept = default;
I2sTxChannel &I2sTxChannel::operator=(I2sTxChannel &&other) noexcept = default;

Status I2sTxChannel::init(const I2sTxConfig &config)
{
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    if (config.sample_rate == 0 || config.bclk_pin < 0 ||
        config.ws_pin < 0 || config.dout_pin < 0) {
        ESP_LOGE(TAG, "Invalid I2S TX configuration");
        return Status::InvalidArg;
    }

    deinit();

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(config.port, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = config.dma_desc_num;
    chan_cfg.dma_frame_num = config.dma_frame_num;
    chan_cfg.auto_clear = true;

    if (const auto err = i2s_new_channel(&chan_cfg, &impl_->handle, nullptr); err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel (TX) failed: %s", esp_err_to_name(err));
        deinit();
        return from_esp_err(err);
    }

    i2s_std_config_t std_cfg{};
    std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(config.sample_rate);
    std_cfg.slot_cfg = make_std_slot_config(config.data_width, config.slot_mode);
    std_cfg.gpio_cfg = {
        .mclk = I2S_GPIO_UNUSED,
        .bclk = to_idf_gpio(config.bclk_pin),
        .ws = to_idf_gpio(config.ws_pin),
        .dout = to_idf_gpio(config.dout_pin),
        .din = I2S_GPIO_UNUSED,
        .invert_flags = {
            .mclk_inv = false,
            .bclk_inv = false,
            .ws_inv = false,
        },
    };

    if (const auto err = i2s_channel_init_std_mode(impl_->handle, &std_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_init_std_mode (TX) failed: %s", esp_err_to_name(err));
        deinit();
        return from_esp_err(err);
    }

    if (const auto err = i2s_channel_enable(impl_->handle); err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_enable (TX) failed: %s", esp_err_to_name(err));
        deinit();
        return from_esp_err(err);
    }

    impl_->enabled = true;
    impl_->sample_rate = config.sample_rate;
    impl_->data_width = config.data_width;
    impl_->slot_mode = config.slot_mode;
    return Status::Ok;
}

void I2sTxChannel::deinit() noexcept
{
    if (!impl_) {
        return;
    }
    if (impl_->handle) {
        if (impl_->enabled) {
            i2s_channel_disable(impl_->handle);
            impl_->enabled = false;
        }
        i2s_del_channel(impl_->handle);
        impl_->handle = nullptr;
    }
    impl_->sample_rate = 0;
}

bool I2sTxChannel::is_initialized() const noexcept
{
    return impl_ && impl_->handle != nullptr && impl_->enabled;
}

uint32_t I2sTxChannel::sample_rate() const noexcept
{
    return impl_ ? impl_->sample_rate : 0;
}

I2sSlotMode I2sTxChannel::slot_mode() const noexcept
{
    return impl_ ? impl_->slot_mode : I2sSlotMode::MonoLeft;
}

Status I2sTxChannel::reconfig(uint32_t sample_rate, I2sSlotMode slot_mode)
{
    if (!impl_ || !impl_->handle) {
        return Status::InvalidState;
    }
    if (sample_rate == 0) {
        return Status::InvalidArg;
    }
    if (sample_rate == impl_->sample_rate && slot_mode == impl_->slot_mode) {
        return Status::Ok;
    }

    if (impl_->enabled) {
        if (const auto err = i2s_channel_disable(impl_->handle); err != ESP_OK) {
            return from_esp_err(err);
        }
        impl_->enabled = false;
    }

    const i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    const i2s_std_slot_config_t slot_cfg = make_std_slot_config(impl_->data_width, slot_mode);

    if (const auto err = i2s_channel_reconfig_std_clock(impl_->handle, &clk_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to reconfigure I2S TX clock to %luHz: %s",
                 static_cast<unsigned long>(sample_rate), esp_err_to_name(err));
        return from_esp_err(err);
    }
    if (const auto err = i2s_channel_reconfig_std_slot(impl_->handle, &slot_cfg); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to reconfigure I2S TX slot: %s", esp_err_to_name(err));
        return from_esp_err(err);
    }
    if (const auto err = i2s_channel_enable(impl_->handle); err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to re-enable I2S TX channel: %s", esp_err_to_name(err));
        return from_esp_err(err);
    }

    impl_->enabled = true;
    impl_->sample_rate = sample_rate;
    impl_->slot_mode = slot_mode;
    return Status::Ok;
}

Status I2sTxChannel::write(std::span<const uint8_t> data,
                           size_t *bytes_written,
                           uint32_t timeout_ms)
{
    if (bytes_written) {
        *bytes_written = 0;
    }
    if (!impl_ || !impl_->handle || !impl_->enabled) {
        return Status::InvalidState;
    }
    if (data.empty()) {
        return Status::Ok;
    }

    size_t written = 0;
    const esp_err_t err = i2s_channel_write(impl_->handle,
                                            data.data(),
                                            data.size(),
                                            &written,
                                            pdMS_TO_TICKS(timeout_ms));
    if (bytes_written) {
        *bytes_written = written;
    }
    return from_esp_err(err);
}

} // namespace HAL
