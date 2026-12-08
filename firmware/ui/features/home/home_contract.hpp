#pragma once

#include <string>
#include <variant>

#include "core/device/device_model.hpp"

namespace UI::Features::Home {

struct HomeState {
    Core::Device::DeviceInfo info{};
    std::string status_text{"语音助手已就绪"};
    std::string badge_text{"在线"};
};

struct LoadHomeInfo {};

struct UpdateHomeStatus {
    std::string status_text;
    std::string badge_text;
};

struct OpenSettingsClicked {};

using HomeIntent = std::variant<LoadHomeInfo, UpdateHomeStatus, OpenSettingsClicked>;

struct NavigateToConfig {};

using HomeEffect = std::variant<NavigateToConfig>;

} // namespace UI::Features::Home
