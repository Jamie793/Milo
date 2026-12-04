#include "hal_i80.hpp"

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_lcd_io_i80.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"

namespace HAL {

namespace {

constexpr const char *TAG = "HAL_I80";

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

struct I80Bus::Impl {
    esp_lcd_i80_bus_handle_t bus = nullptr;
    esp_lcd_panel_io_handle_t io = nullptr;
    TransferDoneCallback on_color_done = nullptr;
    void *user_ctx = nullptr;

    static bool on_trans_done([[maybe_unused]] esp_lcd_panel_io_handle_t io_handle,
                              [[maybe_unused]] esp_lcd_panel_io_event_data_t *edata,
                              void *ctx)
    {
        auto *self = static_cast<Impl *>(ctx);
        if (self != nullptr && self->on_color_done != nullptr) {
            self->on_color_done(self->user_ctx);
        }
        return false;
    }
};

I80Bus::I80Bus()
    : impl_(std::make_unique<Impl>())
{
}

I80Bus::~I80Bus()
{
    deinit();
}

I80Bus::I80Bus(I80Bus &&other) noexcept = default;
I80Bus &I80Bus::operator=(I80Bus &&other) noexcept = default;

Status I80Bus::init(const I80BusConfig &config,
                    TransferDoneCallback on_color_done,
                    void *user_ctx)
{
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    deinit();

    if (config.dc_pin < 0 || config.wr_pin < 0) {
        return Status::InvalidArg;
    }
    for (const PinId pin : config.data_pins) {
        if (pin < 0) {
            return Status::InvalidArg;
        }
    }

    impl_->on_color_done = on_color_done;
    impl_->user_ctx = user_ctx;

    esp_lcd_i80_bus_config_t bus_cfg{};
    bus_cfg.dc_gpio_num = static_cast<gpio_num_t>(config.dc_pin);
    bus_cfg.wr_gpio_num = static_cast<gpio_num_t>(config.wr_pin);
    bus_cfg.clk_src = LCD_CLK_SRC_DEFAULT;
    bus_cfg.bus_width = config.data_pins.size();
    bus_cfg.max_transfer_bytes = config.max_transfer_bytes;
    bus_cfg.dma_burst_size = config.dma_burst_size;
    for (size_t i = 0; i < config.data_pins.size(); ++i) {
        bus_cfg.data_gpio_nums[i] = static_cast<gpio_num_t>(config.data_pins[i]);
    }

    if (const esp_err_t err = esp_lcd_new_i80_bus(&bus_cfg, &impl_->bus); err != ESP_OK) {
        ESP_LOGE(TAG, "esp_lcd_new_i80_bus failed: %s", esp_err_to_name(err));
        deinit();
        return from_esp_err(err);
    }

    esp_lcd_panel_io_i80_config_t io_cfg{};
    io_cfg.cs_gpio_num = static_cast<gpio_num_t>(config.cs_pin);
    io_cfg.pclk_hz = config.pclk_hz;
    io_cfg.trans_queue_depth = config.trans_queue_depth;
    io_cfg.on_color_trans_done = (on_color_done != nullptr) ? &Impl::on_trans_done : nullptr;
    io_cfg.user_ctx = impl_.get();
    io_cfg.lcd_cmd_bits = 8;
    io_cfg.lcd_param_bits = 8;
    io_cfg.dc_levels.dc_idle_level = 0;
    io_cfg.dc_levels.dc_cmd_level = 0;
    io_cfg.dc_levels.dc_dummy_level = 0;
    io_cfg.dc_levels.dc_data_level = 1;
    io_cfg.flags.cs_active_high = config.cs_active_high ? 1U : 0U;
    io_cfg.flags.reverse_color_bits = 0;
    io_cfg.flags.swap_color_bytes = config.swap_color_bytes ? 1U : 0U;
    io_cfg.flags.pclk_active_neg = config.pclk_active_neg ? 1U : 0U;
    io_cfg.flags.pclk_idle_low = config.pclk_idle_low ? 1U : 0U;

    if (const esp_err_t err = esp_lcd_new_panel_io_i80(impl_->bus, &io_cfg, &impl_->io);
        err != ESP_OK) {
        ESP_LOGE(TAG, "esp_lcd_new_panel_io_i80 failed: %s", esp_err_to_name(err));
        deinit();
        return from_esp_err(err);
    }

    return Status::Ok;
}

void I80Bus::deinit() noexcept
{
    if (!impl_) {
        return;
    }
    if (impl_->io != nullptr) {
        (void)esp_lcd_panel_io_del(impl_->io);
        impl_->io = nullptr;
    }
    if (impl_->bus != nullptr) {
        (void)esp_lcd_del_i80_bus(impl_->bus);
        impl_->bus = nullptr;
    }
    impl_->on_color_done = nullptr;
    impl_->user_ctx = nullptr;
}

bool I80Bus::is_initialized() const noexcept
{
    return impl_ && impl_->io != nullptr;
}

void *I80Bus::alloc_draw_buffer(size_t bytes, bool in_psram) const noexcept
{
    if (!is_initialized() || bytes == 0) {
        return nullptr;
    }
    const uint32_t caps = in_psram
                              ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                              : (MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    return esp_lcd_i80_alloc_draw_buffer(impl_->io, bytes, caps);
}

void I80Bus::free_draw_buffer(void *ptr) noexcept
{
    if (ptr != nullptr) {
        heap_caps_free(ptr);
    }
}

Status I80Bus::tx_param(uint8_t cmd, std::span<const uint8_t> params) noexcept
{
    if (!is_initialized()) {
        return Status::InvalidState;
    }
    const void *data = params.empty() ? nullptr : params.data();
    return from_esp_err(esp_lcd_panel_io_tx_param(impl_->io, cmd, data, params.size()));
}

Status I80Bus::tx_color(uint8_t cmd, const void *color_data, size_t bytes) noexcept
{
    if (!is_initialized()) {
        return Status::InvalidState;
    }
    if (color_data == nullptr || bytes == 0) {
        return Status::InvalidArg;
    }
    return from_esp_err(esp_lcd_panel_io_tx_color(impl_->io, cmd, color_data, bytes));
}

} // namespace HAL
