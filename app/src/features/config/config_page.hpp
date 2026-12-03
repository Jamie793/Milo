#pragma once

#include <huxerui/huxerui.h>
#include <functional>

namespace Milo::Features::Config {

huxerui::View ConfigPage(std::function<void()> on_back,
                         std::function<void()> on_open_factory = nullptr);

} // namespace Milo::Features::Config
