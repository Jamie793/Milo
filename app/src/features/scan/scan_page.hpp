#pragma once

#include <huxerui/huxerui.h>
#include <functional>

namespace Milo::Features::Scan {

huxerui::View ScanPage(std::function<void()> on_connected);

} // namespace Milo::Features::Scan
