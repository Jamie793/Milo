#pragma once

#include <huxerui/huxerui.h>
#include <app_resources.h>

#include <optional>
#include <utility>
#include <vector>

#include "core/theme/milo_theme.hpp"

namespace Milo::Widgets {

namespace Detail {

inline constexpr float PAGE_WIDTH = 560.0F;
inline constexpr float PAGE_GUTTER = 18.0F;

inline huxerui::View CenteredPageWidth(huxerui::View content)
{
    using namespace huxerui;
    return Stack {
        std::move(content).With(Frame{.width = PAGE_WIDTH}),
    }.With(Align(HorizontalAlignment::Center, VerticalAlignment::Start));
}

} // namespace Detail

inline huxerui::View Page(huxerui::Column content)
{
    using namespace huxerui;
    return std::move(content).With(
        SafeAreaPadding{},
        Background(Core::Theme::BACKGROUND),
        CrossAlign(CrossAxisAlignment::Stretch)
    );
}

inline huxerui::View PageHeader(huxerui::StringVariant title,
                                std::optional<huxerui::View> leading = std::nullopt,
                                std::vector<huxerui::View> actions = {})
{
    return Detail::CenteredPageWidth(huxerui::TopAppBar(std::move(title), std::move(leading), std::move(actions)));
}

inline huxerui::View PageBody(huxerui::Column content)
{
    using namespace huxerui;
    return ScrollView(Detail::CenteredPageWidth(std::move(content).With(
        Padding(EdgeInsets{8.0F, Detail::PAGE_GUTTER, 24.0F, Detail::PAGE_GUTTER}),
        Spacing(16.0F),
        CrossAlign(CrossAxisAlignment::Stretch)
    ))).With(Grow());
}

inline huxerui::View ActionDock(huxerui::Column content)
{
    using namespace huxerui;
    return Column {
        Divider(),
        Detail::CenteredPageWidth(std::move(content).With(
            Padding(EdgeInsets{12.0F, Detail::PAGE_GUTTER, 14.0F, Detail::PAGE_GUTTER}),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Stretch)
        )),
    }.With(Background(Core::Theme::SURFACE), CrossAlign(CrossAxisAlignment::Stretch));
}

inline huxerui::View PrimaryButton(huxerui::StringVariant label)
{
    using namespace huxerui;
    return Button(std::move(label)).With(Frame{.min_height = 48.0F}, CornerRadius(16.0F));
}

inline huxerui::View QuietButton(huxerui::StringVariant label)
{
    using namespace huxerui;
    return Button(std::move(label)).With(
        Frame{.min_height = 44.0F},
        Background(Core::Theme::PRIMARY_SOFT),
        Foreground(Core::Theme::PRIMARY),
        CornerRadius(14.0F)
    );
}

inline huxerui::View MiloAvatar(float size, float radius)
{
    using namespace huxerui;
    return Stack {
        Image(app::images::milo_logo).Fit(ImageFit::Cover).With(Semantics{.hidden = true}),
    }.With(
        Frame{.width = size, .height = size},
        Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
        Background(Core::Theme::SKY_SOFT),
        Border{.color = Color::White(), .width = 2.0F},
        CornerRadius(radius),
        ClipChildren()
    );
}

} // namespace Milo::Widgets
