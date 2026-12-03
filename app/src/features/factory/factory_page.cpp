#ifdef MILO_FACTORY_MODE
#include "features/factory/factory_page.hpp"

#include <string>

#include "core/device/device_store.hpp"
#include "core/theme/milo_theme.hpp"
#include "widgets/page_chrome.hpp"
#include "widgets/secret_field.hpp"
#include "widgets/section_card.hpp"
#include "widgets/status_banner.hpp"

namespace Milo::Features::Factory {

using namespace huxerui;

[[huxerui::composable]]
View FactoryPage(std::function<void()> on_back)
{
    const auto &env = UseEnvironment<Core::Device::AppEnvironment>();
    auto factory_key = UseState(TextEditingValue::FromText(""));
    auto device_id = UseState(TextEditingValue::FromText(""));
    auto hw_rev = UseState(TextEditingValue::FromText("v1.0"));
    auto factory_lock = UseState(false);
    auto allow_unlock = UseState(false);
    auto status_msg = UseState(std::string{"请输入工厂口令并读取出厂分区"});
    auto is_error = UseState(false);

    const auto read_factory = [=]() {
        if (!env.device_store) {
            return;
        }
        if (const auto fac = env.device_store->load_factory(factory_key.Get().text)) {
            device_id = TextEditingValue::FromText(fac->device_id);
            hw_rev = TextEditingValue::FromText(fac->hw_rev);
            factory_lock = fac->factory_lock;
            is_error = false;
            status_msg = "已读取出厂配置。";
        } else {
            is_error = true;
            status_msg = env.device_store->last_error();
        }
    };
    const auto write_factory = [=]() {
        if (!env.device_store) {
            return;
        }
        const Core::Device::FactoryConfig cfg{
            .device_id = device_id.Get().text,
            .hw_rev = hw_rev.Get().text,
            .factory_lock = factory_lock.Get(),
        };
        if (env.device_store->save_factory(factory_key.Get().text, cfg, allow_unlock.Get(), false)) {
            is_error = false;
            status_msg = "已写入出厂配置。";
        } else {
            is_error = true;
            status_msg = env.device_store->last_error();
        }
    };

    return Widgets::Page(Column {
        Widgets::PageHeader("出厂配置", Widgets::QuietButton("返回").OnClick([on_back]() {
            if (on_back) {
                on_back();
            }
        })),
        Widgets::PageBody(Column {
            Widgets::SectionCard(
                "产线", "设备身份", Core::Theme::LAVENDER_SOFT,
                Column {
                    Widgets::SecretField(
                        "工厂口令", factory_key.Get(), false,
                        [factory_key](const TextEditingValue& v) { factory_key = v; }
                    ),
                    Row { Widgets::QuietButton("读取出厂分区").OnClick(read_factory) },
                    Divider(),
                    Widgets::LabeledField(
                        "设备 ID", device_id.Get(), "例如 Milo_1001",
                        [device_id](const TextEditingValue& v) { device_id = v; }
                    ),
                    Widgets::LabeledField(
                        "硬件版本", hw_rev.Get(), "例如 v1.0",
                        [hw_rev](const TextEditingValue& v) { hw_rev = v; }
                    ),
                    Switch("出厂写保护锁", factory_lock)
                        .OnChanged([factory_lock](bool v) { factory_lock = v; }),
                    Checkbox("本次写入允许解锁覆盖", allow_unlock)
                        .OnChanged([allow_unlock](bool v) { allow_unlock = v; }),
                }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch))
            ),
        }),
        Widgets::ActionDock(Column {
            Widgets::StatusBanner(status_msg.Get(), is_error.Get()),
            Widgets::PrimaryButton("写入出厂分区").OnClick(write_factory),
        }),
    });
}

} // namespace Milo::Features::Factory
#endif
