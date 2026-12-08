#pragma once

#include <functional>
#include <memory>
#include <string_view>

#include "bsp_display.hpp"

namespace UI {

struct AppCallbacks {
    std::function<void()> on_config_saved;
    std::function<void()> on_config_reset;
};

class App {
public:
    explicit App(BSP::Display &display, AppCallbacks callbacks = {});
    ~App();

    App(const App &) = delete;
    App &operator=(const App &) = delete;

    void set_callbacks(AppCallbacks callbacks);

    void show_home(std::string_view status_text = "语音助手已就绪",
                   std::string_view badge_text = "在线");

    void set_home_status(std::string_view status_text, std::string_view badge_text = {});

    void show_config(bool allow_back = false,
                     std::string_view initial_notice = {},
                     bool notice_is_error = false);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace UI
