#include "hal_log.hpp"

#include <array>
#include <cstdarg>
#include <cstdio>

#include "esp_log.h"

namespace HAL {

void log_printf(LogLevel level, const char *tag, const char *fmt, ...)
{
    std::array<char, 256> buf{};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf.data(), buf.size(), fmt, args);
    va_end(args);

    switch (level) {
    case LogLevel::Error:
        ESP_LOGE(tag, "%s", buf.data());
        break;
    case LogLevel::Warn:
        ESP_LOGW(tag, "%s", buf.data());
        break;
    case LogLevel::Debug:
        ESP_LOGD(tag, "%s", buf.data());
        break;
    case LogLevel::Info:
    default:
        ESP_LOGI(tag, "%s", buf.data());
        break;
    }
}

} // namespace HAL
