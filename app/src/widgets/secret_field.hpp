#pragma once

#include <huxerui/huxerui.h>
#include <functional>
#include <string>
#include <utility>

#include "core/theme/milo_theme.hpp"

namespace Milo::Widgets {

/// 奶油风普通文本输入框
inline huxerui::View LabeledField(std::string label,
                                  const huxerui::TextEditingValue &value,
                                  std::string placeholder,
                                  std::function<void(const huxerui::TextEditingValue &)> on_changed)
{
    using namespace huxerui;
    return Column{
        Text(std::move(label), TextRole::Label)
            .With(FontSize(11.5F), Foreground(Core::Theme::TEXT_SECONDARY)),
        TextField(value)
            .Variant(TextFieldVariant::Outlined)
            .Placeholder(std::move(placeholder))
            .OnChanged(std::move(on_changed))
            .With(FontSize(12.5F)),
    }
        .With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

/// 敏感字段输入框（支持“已设置，留空保持不变”提示 + 小眼睛明文/密文切换）
huxerui::View SecretField(std::string label,
                          const huxerui::TextEditingValue &value,
                          bool is_already_set,
                          std::function<void(const huxerui::TextEditingValue &)> on_changed);

} // namespace Milo::Widgets
