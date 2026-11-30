#pragma once

namespace HAL {

enum class LogLevel {
    Error,
    Warn,
    Info,
    Debug,
};

void log_printf(LogLevel level, const char *tag, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

} // namespace HAL
