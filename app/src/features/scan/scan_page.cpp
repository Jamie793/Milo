#include "features/scan/scan_page.hpp"

#include <app_resources.h>

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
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

struct DisplayDevice {
    std::string id;
    std::string adv_name;
    std::string title;
    bool is_saved = false;
    std::optional<int> rssi;
};

View unified_device_row(const DisplayDevice& dev,
                        bool is_swiped,
                        bool is_connecting,
                        bool busy,
                        std::function<void()> on_swipe_open,
                        std::function<void()> on_swipe_close,
                        std::function<void()> connect,
                        std::function<void()> remove)
{
    using namespace Core::Theme;
    Views trailing_action;
    if (dev.is_saved && is_swiped && !busy) {
        trailing_action.Add(Button("移除")
                                .OnClick(std::move(remove))
                                .With(
                                    Frame{.min_width = 72.0F, .min_height = 64.0F},
                                    Background(DANGER_SOFT),
                                    Foreground(DANGER),
                                    CornerRadius(15.0F),
                                    FontSize(13.5F)
                                ));
    }

    Views title_badges;
    if (dev.is_saved) {
        title_badges.Add(Widgets::PillBadge("历史", LAVENDER_SOFT, LAVENDER));
    }

    Views rssi_line;
    if (dev.rssi.has_value()) {
        rssi_line.Add(
            Text::Format(TextRole::Label, "{} · {} dBm", signal_quality(*dev.rssi), *dev.rssi)
                .LineLimit(1)
                .Overflow(TextOverflow::Ellipsis)
                .With(FontSize(12.0F), Foreground(*dev.rssi < -75 ? TEXT_SECONDARY : MINT)));
    }

    View right_indicator = is_connecting
        ? View(Row {
              ProgressCircle().With(Frame{.width = 18.0F, .height = 18.0F}),
              Text("连接中…", TextRole::Label)
                  .With(FontSize(12.5F), Foreground(PRIMARY)),
          }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)))
        : View(Text("›", TextRole::Title)
                   .With(FontSize(20.0F), Foreground(TEXT_SECONDARY)));

    auto card = Row {
        Widgets::MiloAvatar(40.0F, 12.0F),
        Column {
            Row {
                Text(dev.title, TextRole::Title).LineLimit(1).Overflow(TextOverflow::Ellipsis)
                    .With(FontSize(16.0F), Foreground(TEXT_PRIMARY)),
                std::move(title_badges),
            }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
            Text(dev.id, TextRole::Label).LineLimit(1).Overflow(TextOverflow::MiddleEllipsis)
                .With(FontSize(12.0F), Foreground(TEXT_SECONDARY)),
            std::move(rssi_line),
        }.With(Spacing(3.0F), Grow()),
        std::move(right_indicator),
    }.With(
        Padding(12.0F),
        Spacing(10.0F),
        Grow(),
        CrossAlign(CrossAxisAlignment::Center),
        Background(is_connecting ? PRIMARY_SOFT : SURFACE_WARM),
        CornerRadius(15.0F)
    );

    if (dev.is_saved) {
        card = std::move(card)
                   .With(DragGesture{.axis = Axis::Horizontal, .minimum_distance = 12.0F})
                   .On<DragEvents::Changed>(
                       [busy, is_swiped, on_swipe_open, on_swipe_close](const DragEvent& ev) {
                           if (busy) {
                               return;
                           }
                           if (!is_swiped && ev.translation.x <= -32.0F && on_swipe_open) {
                               on_swipe_open();
                           } else if (is_swiped && ev.translation.x >= 24.0F && on_swipe_close) {
                               on_swipe_close();
                           }
                       })
                   .On<DragEvents::Ended>(
                       [busy, is_swiped, on_swipe_open, on_swipe_close](const DragEvent& ev) {
                           if (busy) {
                               return;
                           }
                           if (ev.translation.x <= -28.0F && on_swipe_open) {
                               on_swipe_open();
                           } else if (is_swiped && ev.translation.x >= 20.0F && on_swipe_close) {
                               on_swipe_close();
                           }
                       })
                   .OnClick([busy, is_swiped, on_swipe_close, connect = std::move(connect)]() {
                       if (busy) {
                           return;
                       }
                       if (is_swiped) {
                           if (on_swipe_close) {
                               on_swipe_close();
                           }
                           return;
                       }
                       if (connect) {
                           connect();
                       }
                   });
    } else {
        card = std::move(card).OnClick([busy, connect = std::move(connect)]() {
            if (!busy && connect) {
                connect();
            }
        });
    }

    return Row {
        std::move(card),
        std::move(trailing_action),
    }.With(
        Spacing(8.0F),
        CrossAlign(CrossAxisAlignment::Center)
    ).Key("dev-" + dev.id);
}

} // namespace

[[huxerui::composable]]
View ScanPage(std::function<void()> on_connected,
              std::string notice_msg,
              std::function<void()> on_clear_notice)
{
    const auto &env = UseEnvironment<Core::Device::AppEnvironment>();
    const auto tasks = UseTaskScope();
    auto devices = UseState(std::vector<Core::Ble::ScanDevice>{});
    auto saved_devices = UseState(env.device_store ? env.device_store->saved_devices()
                                                   : std::vector<Core::Device::SavedDevice>{});
    auto swiped_device_id = UseState(std::string{});
    auto connecting_id = UseState(std::string{});
    auto phase = UseState(ScanPhase::Idle);
    auto error = UseState(std::string{});

    auto start_scan = [ble = env.ble, devices, phase, error, on_clear_notice]() {
        error = std::string{};
        if (on_clear_notice) {
            on_clear_notice();
        }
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
    const auto& saved = saved_devices.Get();

    std::unordered_map<std::string, const Core::Ble::ScanDevice*> found_by_id;
    for (const auto& dev : found) {
        found_by_id[dev.id] = &dev;
    }

    std::vector<DisplayDevice> merged;
    merged.reserve(saved.size() + found.size());
    for (const auto& s : saved) {
        DisplayDevice item{};
        item.id = s.id;
        item.adv_name = s.name;
        item.title = !s.device_id.empty() ? s.device_id
                     : !s.name.empty()    ? s.name
                                          : "Milo 米诺";
        item.is_saved = true;
        if (const auto it = found_by_id.find(s.id); it != found_by_id.end()) {
            item.rssi = it->second->rssi;
            if (!it->second->name.empty()) {
                item.adv_name = it->second->name;
            }
            found_by_id.erase(it);
        }
        merged.push_back(std::move(item));
    }
    for (const auto& dev : found) {
        if (found_by_id.find(dev.id) == found_by_id.end()) {
            continue;
        }
        merged.push_back(DisplayDevice{
            .id = dev.id,
            .adv_name = dev.name,
            .title = dev.name.empty() ? "Milo 米诺" : dev.name,
            .is_saved = false,
            .rssi = dev.rssi,
        });
    }

    const bool busy_connecting = !connecting_id.Get().empty();
    View device_list = merged.empty()
        ? empty_radar(current_phase)
        : View(Column {
            ForEach(merged, [&](const DisplayDevice& dev) {
                const bool is_swiped = (swiped_device_id.Get() == dev.id);
                const bool is_connecting = (connecting_id.Get() == dev.id);
                return unified_device_row(
                    dev,
                    is_swiped,
                    is_connecting,
                    busy_connecting,
                    [swiped_device_id, id = dev.id]() { swiped_device_id = id; },
                    [swiped_device_id]() { swiped_device_id = std::string{}; },
                    [tasks, store = env.device_store, id = dev.id, adv_name = dev.adv_name,
                     on_connected, error, on_clear_notice, swiped_device_id, connecting_id]() {
                        if (!connecting_id.Get().empty()) {
                            return;
                        }
                        swiped_device_id = std::string{};
                        error = std::string{};
                        if (on_clear_notice) {
                            on_clear_notice();
                        }
                        if (!store) {
                            error = "蓝牙服务未就绪";
                            return;
                        }
                        connecting_id = id;
                        tasks.Launch([store, id, adv_name, on_connected, error,
                                      connecting_id]() -> Task<void> {
                            const bool ok = co_await RunWorker([store, id, adv_name]() {
                                return store->connect(id, adv_name);
                            });
                            connecting_id = std::string{};
                            if (ok) {
                                if (on_connected) {
                                    on_connected();
                                }
                            } else {
                                error = store->last_error().empty()
                                            ? "连接失败：请长按设备 BOOT 键 1 秒（听到提示音）进入蓝牙配网模式后重试。"
                                            : store->last_error();
                            }
                        });
                    },
                    [store = env.device_store, id = dev.id, saved_devices, swiped_device_id]() {
                        swiped_device_id = std::string{};
                        if (store) {
                            store->remove_saved_device(id);
                            saved_devices = store->saved_devices();
                        }
                    });
            }),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));

    Views notice;
    if (!error.Get().empty()) {
        notice.Add(Widgets::StatusBanner(error.Get(), true));
    } else if (!notice_msg.empty()) {
        notice.Add(Widgets::StatusBanner(notice_msg, false));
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
                !merged.empty() ? std::to_string(merged.size()) + " 台" : "蓝牙",
                "设备列表",
                Core::Theme::MINT_SOFT,
                std::move(device_list)
            ),
        }),
        Widgets::ActionDock(Column {
            Widgets::PrimaryButton(search_label)
                .OnClick(start_scan)
                .With(Enabled{!searching && !busy_connecting}),
            Text("已配网设备长按 BOOT 键 1 秒（听到提示音）即可进入配网模式。", TextRole::Label)
                .Align(TextAlign::Center)
                .With(FontSize(12.0F), Foreground(Core::Theme::TEXT_SECONDARY)),
        }),
    });
}

} // namespace Milo::Features::Scan
