#pragma once

#include <huxerui/huxerui.h>
#include <string>
#include <utility>

#include "core/theme/milo_theme.hpp"

namespace Milo::Widgets {

inline huxerui::View StatusBanner(std::string message, bool is_error = false)
{
    using namespace huxerui;
    const Color bg = is_error ? Core::Theme::DANGER_SOFT : Core::Theme::BUTTER_SOFT;
    const Color fg = is_error ? Core::Theme::DANGER : Core::Theme::TEXT_PRIMARY;

    return Row {
        Text(is_error ? "!" : "i", TextRole::Label)
            .Align(TextAlign::Center)
            .VerticalAlign(TextVerticalAlign::Center)
            .With(
                Frame{.width = 22.0F, .height = 22.0F},
                Background(is_error ? Core::Theme::DANGER : Core::Theme::BUTTER),
                Foreground(is_error ? Color::White() : Core::Theme::TEXT_PRIMARY),
                CornerRadius(Core::Theme::PILL_RADIUS),
                Semantics{.hidden = true}
            ),
        Text(std::move(message)).With(
            FontSize(13.0F),
            Foreground(fg),
            Grow(),
            Semantics{.live_region = is_error ? SemanticLiveRegion::Assertive : SemanticLiveRegion::Polite}
        ),
    }.With(
        Padding(EdgeInsets::Symmetric(12.0F, 9.0F)),
        Spacing(9.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background(bg),
        Border{.color = Core::Theme::BORDER, .width = 1.0F},
        CornerRadius(14.0F)
    );
}

} // namespace Milo::Widgets
