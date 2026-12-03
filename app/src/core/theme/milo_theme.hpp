#pragma once

#include <huxerui/huxerui.h>

namespace Milo::Core::Theme {

inline constexpr huxerui::Color BACKGROUND = huxerui::Color::Rgb(0xFF, 0xF8, 0xF5);
inline constexpr huxerui::Color SURFACE = huxerui::Color::Rgb(0xFF, 0xFD, 0xFA);
inline constexpr huxerui::Color SURFACE_WARM = huxerui::Color::Rgb(0xFF, 0xF1, 0xED);
inline constexpr huxerui::Color BORDER = huxerui::Color::Rgb(0xEF, 0xDD, 0xD9);
inline constexpr huxerui::Color CONTROL_BORDER = huxerui::Color::Rgb(0xA3, 0x86, 0x92);

inline constexpr huxerui::Color PRIMARY = huxerui::Color::Rgb(0xB0, 0x34, 0x57);
inline constexpr huxerui::Color PRIMARY_SOFT = huxerui::Color::Rgb(0xFB, 0xE3, 0xEB);
inline constexpr huxerui::Color PEACH = huxerui::Color::Rgb(0xFF, 0xF1, 0xDC);
inline constexpr huxerui::Color MINT = huxerui::Color::Rgb(0x25, 0x6C, 0x57);
inline constexpr huxerui::Color MINT_SOFT = huxerui::Color::Rgb(0xE1, 0xF3, 0xEB);
inline constexpr huxerui::Color BUTTER = huxerui::Color::Rgb(0xF2, 0xD9, 0x98);
inline constexpr huxerui::Color BUTTER_SOFT = huxerui::Color::Rgb(0xFF, 0xF5, 0xDA);
inline constexpr huxerui::Color LAVENDER = huxerui::Color::Rgb(0x5F, 0x4C, 0x8F);
inline constexpr huxerui::Color LAVENDER_SOFT = huxerui::Color::Rgb(0xF1, 0xEB, 0xFC);
inline constexpr huxerui::Color SKY_SOFT = huxerui::Color::Rgb(0xE7, 0xF4, 0xFC);
inline constexpr huxerui::Color DANGER = huxerui::Color::Rgb(0xA6, 0x28, 0x40);
inline constexpr huxerui::Color DANGER_SOFT = huxerui::Color::Rgb(0xFD, 0xE9, 0xED);

inline constexpr huxerui::Color TEXT_PRIMARY = huxerui::Color::Rgb(0x40, 0x2C, 0x35);
inline constexpr huxerui::Color TEXT_SECONDARY = huxerui::Color::Rgb(0x70, 0x57, 0x62);

inline constexpr float CARD_RADIUS = 20.0F;
inline constexpr float HERO_RADIUS = 26.0F;
inline constexpr float INPUT_RADIUS = 14.0F;
inline constexpr float PILL_RADIUS = 999.0F;

[[nodiscard]] inline huxerui::ThemeSpec build_milo_theme_spec()
{
    auto spec = huxerui::MaterialLightThemeSpec();
    spec.colors.primary = PRIMARY;
    spec.colors.on_primary = huxerui::Color::White();
    spec.colors.primary_container = PRIMARY_SOFT;
    spec.colors.on_primary_container = PRIMARY;

    spec.colors.secondary = MINT;
    spec.colors.on_secondary = huxerui::Color::White();
    spec.colors.secondary_container = MINT_SOFT;
    spec.colors.on_secondary_container = MINT;

    spec.colors.tertiary_container = LAVENDER_SOFT;
    spec.colors.on_tertiary_container = LAVENDER;

    spec.colors.background = BACKGROUND;
    spec.colors.surface = SURFACE;
    spec.colors.surface_container_low = SURFACE;
    spec.colors.surface_container = SURFACE;
    spec.colors.surface_container_high = SURFACE_WARM;
    spec.colors.surface_container_highest = SURFACE_WARM;
    spec.colors.on_surface = TEXT_PRIMARY;
    spec.colors.on_surface_variant = TEXT_SECONDARY;
    spec.colors.outline = CONTROL_BORDER;
    spec.colors.error = DANGER;

    spec.typography.headline_small = 25.0F;
    spec.typography.title_large = 18.0F;
    spec.typography.body_large = 15.0F;
    spec.typography.body_medium = 14.0F;
    spec.typography.body_small = 12.0F;
    spec.typography.label_large = 14.0F;

    spec.shapes.extra_small = 8.0F;
    spec.shapes.small = INPUT_RADIUS;
    spec.shapes.medium = 16.0F;
    spec.shapes.large = CARD_RADIUS;
    spec.shapes.extra_large = HERO_RADIUS;

    spec.interactions.focus_ring = huxerui::FocusRing{PRIMARY, 1.5F, 1.5F};
    return spec;
}

[[nodiscard]] inline huxerui::ThemeDefinition build_milo_theme()
{
    using namespace huxerui;
    auto definition = MaterialThemeDefinition(build_milo_theme_spec());
    definition.Set(TopAppBarStyle{
        .background = BACKGROUND,
        .title_style = {Font::System(20.0F).WithWeight(FontWeight::Bold), TEXT_PRIMARY},
        .height = 60.0F,
        .horizontal_padding = 18.0F,
        .title_inset = 18.0F,
        .title_spacing = 12.0F,
    });
    definition.Set(TabsStyle{
        .label_style = {Font::System(14.0F).WithWeight(FontWeight::SemiBold), TEXT_SECONDARY},
        .selected_label = PRIMARY,
        .indicator = PRIMARY,
        .indicator_sizing = TabIndicatorSizing::Content,
        .indicator_min_width = 32.0F,
        .indicator_height = 3.0F,
        .indicator_corner_radius = 2.0F,
        .minimum_height = 48.0F,
        .expand_items = true,
    });
    definition.Set(SliderStyle{
        .height = 44.0F,
        .track_height = 6.0F,
        .inactive_track = PRIMARY_SOFT,
        .active_track = PRIMARY,
        .thumb = PRIMARY,
        .thumb_width = 18.0F,
        .thumb_height = 18.0F,
        .hovered_thumb_width = 20.0F,
        .hovered_thumb_height = 20.0F,
        .pressed_thumb_width = 20.0F,
        .pressed_thumb_height = 20.0F,
        .thumb_track_gap = 3.0F,
        .track_inside_corner_radius = 3.0F,
    });
    definition.Set(DividerStyle{.color = BORDER});
    return definition;
}

[[nodiscard]] inline huxerui::Brush hero_gradient_brush()
{
    return huxerui::LinearGradient{
        .start = {0.0F, 0.0F},
        .end = {1.0F, 1.0F},
        .stops = {
            {0.0F, huxerui::Color::Rgb(0xFF, 0xE8, 0xEF)},
            {0.62F, huxerui::Color::Rgb(0xFF, 0xF5, 0xED)},
            {1.0F, PEACH},
        },
    };
}

} // namespace Milo::Core::Theme
