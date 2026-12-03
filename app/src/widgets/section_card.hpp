#pragma once

#include <huxerui/huxerui.h>
#include <string>
#include <utility>

#include "core/theme/milo_theme.hpp"

namespace Milo::Widgets {

inline huxerui::View PillBadge(std::string label,
                               huxerui::Color bg,
                               huxerui::Color fg = Core::Theme::TEXT_PRIMARY)
{
    using namespace huxerui;
    return Text(std::move(label), TextRole::Label)
        .With(
            FontSize(12.0F),
            Padding(EdgeInsets::Symmetric(9.0F, 4.0F)),
            Background(bg),
            Foreground(fg),
            CornerRadius(Core::Theme::PILL_RADIUS));
}

inline huxerui::View SectionCard(std::string badge_text,
                                 std::string title,
                                 huxerui::Color badge_bg,
                                 huxerui::View body)
{
    using namespace huxerui;
    return Column {
        Row {
            PillBadge(std::move(badge_text), badge_bg),
            Text(std::move(title), TextRole::Title).With(
                FontSize(17.0F), Foreground(Core::Theme::TEXT_PRIMARY), Grow()
            ),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
        Divider(),
        std::move(body),
    }.With(
        Padding(16.0F),
        Spacing(12.0F),
        CrossAlign(CrossAxisAlignment::Stretch),
        Background(Core::Theme::SURFACE),
        Border{.color = Core::Theme::BORDER, .width = 1.0F},
        CornerRadius(Core::Theme::CARD_RADIUS),
        Shadow{
            .color = Color::Rgb(104, 56, 72, 0.08F),
            .offset = {0.0F, 4.0F},
            .blur_radius = 12.0F,
            .spread = -3.0F,
        }
    );
}

} // namespace Milo::Widgets
