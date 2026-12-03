#pragma once

#include <huxerui/huxerui.h>
#include <functional>
#include <string>

namespace Milo::Features::Config {

huxerui::View ConfigPage(std::function<void(std::string notice)> on_back,
                         std::function<void()> on_open_factory = nullptr);

} // namespace Milo::Features::Config
