#include "features/scan/scan_page.hpp"

#include <app_resources.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/ble/ble_model.hpp"
#include "core/device/device_store.hpp"
#include "core/theme/milo_theme.hpp"
#include "widgets/page_chrome.hpp"
#include "widgets/section_card.hpp"
#include "widgets/status_banner.hpp"

namespace Milo::Features::Scan {

using namespace huxerui;

namespace {

enum class ScanPhase {
    Idle,
    Searching,
    Finished,
};

std::string_view signal_quality(int rssi)
{
    if (rssi >= -60) {
        return "信号极佳";
    }
    if (rssi >= -75) {
        return "信号良好";
    }
    return "信号偏弱";
}

View welcome_card()
{
    using namespace Core::Theme;
    return Row {
        Column {
            Widgets::PillBadge("很高兴认识你", SURFACE, PRIMARY),
            Text("和米诺\n打个招呼", TextRole::Title)
                .Style(TextStyle{Font::System(26.0F).WithWeight(FontWeight::Bold), TEXT_PRIMARY}),
            Text("连上蓝牙，帮米诺设置网络和语音。")
                .With(FontSize(13.0F), Foreground(TEXT_SECONDARY)),
        }.With(Spacing(8.0F), Grow()),
        Stack {
            Image(app::images::milo_sticker).Fit(ImageFit::Contain)
                .With(Frame{.width = 128.0F, .height = 128.0F}, Semantics{.hidden = true}),
            Widgets::MiloAvatar(104.0F, 28.0F),
        }.With(Align(HorizontalAlignment::Center, VerticalAlignment::Center)),
    }.With(
        Padding(16.0F),
        Spacing(10.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background(hero_gradient_brush()),
        Border{.color = BORDER, .width = 1.0F},
        CornerRadius(HERO_RADIUS)
    );
}

View empty_radar(ScanPhase phase)
{
    using namespace Core::Theme;
    const bool searching = phase == ScanPhase::Searching;
    const bool finished = phase == ScanPhase::Finished;
    return Column {
        searching
            ? View(ProgressCircle().With(Frame{.width = 72.0F, .height = 72.0F}))
            : View(Image(app::images::bluetooth_radar).Fit(ImageFit::Contain)
                       .With(Frame{.width = 72.0F, .height = 72.0F}, Semantics{.hidden = true})),
        Text(searching ? "正在寻找米诺…" : finished ? "暂时没找到米诺" : "等待发现附近设备",
             TextRole::Title)
            .Align(TextAlign::Center)
            .With(FontSize(16.0F), Foreground(TEXT_PRIMARY)),
        Text(searching ? "让手机和米诺靠近一点。"
                       : finished ? "确认米诺已进入蓝牙配网模式，再搜索一次。"
                                  : "先让米诺进入蓝牙配网模式，然后开始搜索。")
            .Align(TextAlign::Center)
            .With(FontSize(13.0F), Foreground(TEXT_SECONDARY)),
    }.With(
        Padding(EdgeInsets::Symmetric(12.0F, 18.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background(SKY_SOFT),
        CornerRadius(16.0F)
    );
}

View device_row(const Core::Ble::ScanDevice& dev, std::function<void()> connect)
{
    using namespace Core::Theme;
    return Row {
        Widgets::MiloAvatar(40.0F, 12.0F),
        Column {
            Text(dev.name, TextRole::Title).LineLimit(1).Overflow(TextOverflow::Ellipsis)
                .With(FontSize(16.0F), Foreground(TEXT_PRIMARY)),
            Text(dev.id, TextRole::Label).LineLimit(1).Overflow(TextOverflow::MiddleEllipsis)
                .With(FontSize(12.0F), Foreground(TEXT_SECONDARY)),
            Text::Format(TextRole::Label, "{} · {} dBm", signal_quality(dev.rssi), dev.rssi)
                .LineLimit(1).Overflow(TextOverflow::Ellipsis)
                .With(FontSize(12.0F), Foreground(dev.rssi < -75 ? TEXT_SECONDARY : MINT)),
        }.With(Spacing(2.0F), Grow()),
        Widgets::QuietButton("连接").OnClick(std::move(connect)),
    }.With(
        Padding(10.0F),
        Spacing(8.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background(SURFACE_WARM),
        CornerRadius(15.0F)
    ).Key(dev.id);
}

} // namespace

[[huxerui::composable]]
View ScanPage(std::function<void()> on_connected)
{
    const auto &env = UseEnvironment<Core::Device::AppEnvironment>();
    auto devices = UseState(std::vector<Core::Ble::ScanDevice>{});
    auto phase = UseState(ScanPhase::Idle);
    auto error = UseState(std::string{});

    auto start_scan = [ble = env.ble, devices, phase, error]() {
        error = std::string{};
        if (!ble) {
            error = "蓝牙服务未就绪";
            return;
        }
        phase = ScanPhase::Searching;
        ble->set_scan_callback([devices, phase](const std::vector<Core::Ble::ScanDevice>& found) {
            devices = found;
            phase = ScanPhase::Finished;
        });
        if (!ble->start_scan()) {
            phase = ScanPhase::Idle;
            error = "无法开始搜索，请重试。";
        }
    };

    const auto current_phase = phase.Get();
    const bool searching = current_phase == ScanPhase::Searching;
    const auto& found = devices.Get();
    View nearby = found.empty()
        ? empty_radar(current_phase)
        : View(Column {
            ForEach(found, [&](const Core::Ble::ScanDevice& dev) {
                return device_row(dev, [store = env.device_store, dev, on_connected, error]() {
                    if (store && store->connect(dev.id, dev.name)) {
                        if (on_connected) {
                            on_connected();
                        }
                    } else {
                        error = store ? store->last_error() : "连接失败，请重试。";
                    }
                });
            }),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));

    Views notice;
    if (!error.Get().empty()) {
        notice.Add(Widgets::StatusBanner(error.Get(), true));
    }

    const char* search_label = searching ? "正在搜索…"
        : current_phase == ScanPhase::Finished ? "重新搜索" : "搜索附近设备";
    return Widgets::Page(Column {
        Widgets::PageHeader("Milo 米诺", std::nullopt, {
            Widgets::PillBadge("蓝牙配网", Core::Theme::LAVENDER_SOFT, Core::Theme::LAVENDER),
        }),
        Widgets::PageBody(Column {
            welcome_card(),
            std::move(notice),
            Widgets::SectionCard(
                current_phase == ScanPhase::Finished ? std::to_string(found.size()) + " 台" : "蓝牙",
                "附近的设备",
                Core::Theme::MINT_SOFT,
                std::move(nearby)
            ),
        }),
        Widgets::ActionDock(Column {
            Widgets::PrimaryButton(search_label).OnClick(start_scan).With(Enabled{!searching}),
            Text("首次开机时，米诺会自动进入配网模式。", TextRole::Label)
                .Align(TextAlign::Center)
                .With(FontSize(12.0F), Foreground(Core::Theme::TEXT_SECONDARY)),
        }),
    });
}

} // namespace Milo::Features::Scan
