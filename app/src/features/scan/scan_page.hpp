#pragma once

#include <huxerui/huxerui.h>
#include <functional>
#include <string>

namespace Milo::Features::Scan {

huxerui::View ScanPage(std::function<void()> on_connected,
                       std::string notice_msg = {},
                       std::function<void()> on_clear_notice = nullptr);

} // namespace Milo::Features::Scan
