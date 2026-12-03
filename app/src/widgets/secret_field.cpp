#include "widgets/secret_field.hpp"

#include "core/theme/milo_theme.hpp"

namespace Milo::Widgets {

using namespace huxerui;

[[huxerui::composable]]
View SecretField(std::string label,
                 const TextEditingValue &value,
                 bool is_already_set,
                 std::function<void(const TextEditingValue &)> on_changed)
{
    auto visible = UseState(false);
    const bool show_plain = visible.Get();

    return Column{
        Row{
            Text(std::move(label), TextRole::Label)
                .With(FontSize(11.5F), Foreground(Core::Theme::TEXT_SECONDARY), Grow()),
            is_already_set
                ? Text("已设置", TextRole::Label)
                      .With(
                          FontSize(10.0F),
                          Padding(EdgeInsets::Symmetric(7.0F, 2.0F)),
                          Background(Core::Theme::MINT_SOFT),
                          Foreground(Core::Theme::TEXT_PRIMARY),
                          CornerRadius(99.0F))
                : View(Text("")),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
        Row{
            TextField(value)
                .Variant(TextFieldVariant::Outlined)
                .Secure(!show_plain)
                .Placeholder(is_already_set ? "留空保持原密码 ✨" : "请输入")
                .OnChanged(std::move(on_changed))
                .With(FontSize(12.5F), Grow()),
            Text(show_plain ? "🙈" : "👁", TextRole::Label)
                .With(
                    FontSize(15.0F),
                    Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
                    Background(show_plain ? Core::Theme::PRIMARY_SOFT : Core::Theme::SURFACE_WARM),
                    Border{.color = Core::Theme::BORDER, .width = 0.8F},
                    CornerRadius(12.0F))
                .OnClick([visible]() { visible = !visible.Get(); }),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
    }
        .With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace Milo::Widgets
