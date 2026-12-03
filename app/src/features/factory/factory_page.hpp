#pragma once

#ifdef MILO_FACTORY_MODE
#include <huxerui/huxerui.h>
#include <functional>

namespace Milo::Features::Factory {

huxerui::View FactoryPage(std::function<void()> on_back);

} // namespace Milo::Features::Factory
#endif
