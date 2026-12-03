#include "features/config/config_page.hpp"

#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "core/device/device_store.hpp"
#include "core/theme/milo_theme.hpp"
#include "widgets/page_chrome.hpp"
#include "widgets/secret_field.hpp"
#include "widgets/section_card.hpp"
#include "widgets/status_banner.hpp"

namespace Milo::Features::Config {

using namespace huxerui;

namespace {

enum class ConfigTab {
    Network,
    Voice,
    Audio,
};

} // namespace

[[huxerui::composable]]
View ConfigPage(std::function<void()> on_back,
                std::function<void()> on_open_factory)
{
    const auto &env = UseEnvironment<Core::Device::AppEnvironment>();
    static const Core::Device::DeviceState empty_state;
    const auto& initial = env.device_store ? env.device_store->state() : empty_state;

    auto active_tab = UseState(ConfigTab::Network);
    auto wifi_ssid = UseState(TextEditingValue::FromText(initial.config.wifi_ssid));
    auto wifi_pass = UseState(TextEditingValue::FromText(initial.config.wifi_pass));
    auto scanned_aps = UseState(std::vector<Core::Device::WifiAp>{});

    auto use_astrbot = UseState(initial.config.use_astrbot);
    auto ab_ws_url = UseState(TextEditingValue::FromText(initial.config.ab_ws_url));
    auto ab_token = UseState(TextEditingValue::FromText(initial.config.ab_token));

    auto stt_url = UseState(TextEditingValue::FromText(initial.config.stt_base_url));
    auto stt_key = UseState(TextEditingValue::FromText(initial.config.stt_api_key));
    auto stt_model = UseState(TextEditingValue::FromText(initial.config.stt_model));

    auto tts_url = UseState(TextEditingValue::FromText(initial.config.tts_base_url));
    auto tts_key = UseState(TextEditingValue::FromText(initial.config.tts_api_key));
    auto tts_model = UseState(TextEditingValue::FromText(initial.config.tts_model));
    auto tts_voice = UseState(TextEditingValue::FromText(initial.config.tts_voice));

    auto llm_url = UseState(TextEditingValue::FromText(initial.config.llm_base_url));
    auto llm_key = UseState(TextEditingValue::FromText(initial.config.llm_api_key));
    auto llm_model = UseState(TextEditingValue::FromText(initial.config.llm_model));

    auto spk_volume = UseState(static_cast<float>(initial.config.spk_volume));
    auto spk_gain = UseState(static_cast<float>(initial.config.spk_gain));

    auto reboot_after_save = UseState(true);
    auto status_msg = UseState(std::string{});
    auto is_error = UseState(false);
    auto version_taps = UseState(0);

    auto on_save = [=]() {
        if (!env.device_store) {
            return;
        }
        if (wifi_ssid.Get().text.empty()) {
            is_error = true;
            status_msg = "请先填写或扫描选择 Wi-Fi 名称哦~";
            return;
        }
        if (use_astrbot.Get() && ab_ws_url.Get().text.empty()) {
            is_error = true;
            status_msg = "已开启 AstrBot 后端，请填写 WebSocket 地址 (如 ws://192.168.1.10:8765)";
            return;
        }
        if (!use_astrbot.Get() && llm_url.Get().text.empty()) {
            is_error = true;
            status_msg = "直连 LLM 模式请先填写 LLM Base URL 哦~";
            return;
        }
        auto draft = env.device_store->state().config;
        draft.wifi_ssid = wifi_ssid.Get().text;
        draft.wifi_pass = wifi_pass.Get().text;
        draft.use_astrbot = use_astrbot.Get();
        draft.ab_ws_url = ab_ws_url.Get().text;
        draft.ab_token = ab_token.Get().text;
        draft.stt_base_url = stt_url.Get().text;
        draft.stt_api_key = stt_key.Get().text;
        draft.stt_model = stt_model.Get().text;
        draft.tts_base_url = tts_url.Get().text;
        draft.tts_api_key = tts_key.Get().text;
        draft.tts_model = tts_model.Get().text;
        draft.tts_voice = tts_voice.Get().text;
        draft.llm_base_url = llm_url.Get().text;
        draft.llm_api_key = llm_key.Get().text;
        draft.llm_model = llm_model.Get().text;
        draft.spk_volume = static_cast<int>(std::lround(spk_volume.Get()));
        draft.spk_gain = static_cast<double>(spk_gain.Get());

        if (env.device_store->save_diff(draft, reboot_after_save.Get())) {
            is_error = false;
            status_msg = reboot_after_save.Get()
                             ? "配置已保存，米诺正在重启。"
                             : "配置已写入米诺。";
            if (reboot_after_save.Get() && on_back) {
                on_back();
            }
        } else {
            is_error = true;
            status_msg = env.device_store->last_error();
        }
    };

    auto device_version = Text::Format(TextRole::Label, "固件 {}  ·  硬件 {}",
                                       initial.info.fw.empty() ? "-" : initial.info.fw,
                                       initial.info.hw_rev.empty() ? "-" : initial.info.hw_rev)
        .With(FontSize(12.0F), Foreground(Core::Theme::TEXT_SECONDARY));
    if (on_open_factory) {
        device_version = std::move(device_version).OnClick([on_open_factory, version_taps]() {
            const int next = version_taps.Get() + 1;
            if (next == 7) {
                version_taps = 0;
                on_open_factory();
            } else {
                version_taps = next;
            }
        });
    }

    auto device_card = Row {
        Widgets::MiloAvatar(54.0F, 17.0F),
        Column {
            Text(initial.info.device_id.empty() ? "Milo 米诺" : initial.info.device_id, TextRole::Title)
                .LineLimit(1).Overflow(TextOverflow::Ellipsis)
                .With(Foreground(Core::Theme::TEXT_PRIMARY)),
            device_version,
        }.With(Spacing(4.0F), Grow()),
        Widgets::PillBadge("已连接", Core::Theme::MINT_SOFT, Core::Theme::MINT),
    }.With(
        Padding(14.0F),
        Spacing(10.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background(Core::Theme::hero_gradient_brush()),
        Border{.color = Core::Theme::BORDER, .width = 1.0F},
        CornerRadius(Core::Theme::CARD_RADIUS)
    );

    auto tab_bar = Tabs({"网络", "语音", "音频"}, static_cast<std::size_t>(active_tab.Get()))
        .OnChanged([active_tab](std::size_t index) { active_tab = static_cast<ConfigTab>(index); })
        .With(
            Background(Core::Theme::SURFACE),
            Border{.color = Core::Theme::BORDER, .width = 1.0F},
            CornerRadius(16.0F),
            ClipChildren()
        );

    View tab_content;
    if (active_tab.Get() == ConfigTab::Network) {
        Views ap_results;
        if (!scanned_aps.Get().empty()) {
            ap_results.Add(Flow {
                ForEach(scanned_aps.Get(), [&](const Core::Device::WifiAp& ap) {
                    return Chip(ap.ssid + " · " + std::to_string(ap.rssi) + " dBm",
                                wifi_ssid.Get().text == ap.ssid)
                        .OnChanged([wifi_ssid, ssid = ap.ssid](bool) {
                            wifi_ssid = TextEditingValue::FromText(ssid);
                        })
                        .With(Frame{.min_height = 40.0F}, FontSize(13.0F));
                }),
            }.With(Spacing(6.0F)));
        }
        tab_content = Column{
            Widgets::SectionCard(
                "Wi-Fi",
                "无线网络配置",
                Core::Theme::MINT_SOFT,
                Column{
                    Widgets::LabeledField(
                        "Wi-Fi 名称 (SSID)",
                        wifi_ssid.Get(),
                        "输入或扫描周边热点",
                        [wifi_ssid](const TextEditingValue &v) { wifi_ssid = v; }),
                    Row {
                        Widgets::QuietButton("扫描 Wi-Fi 热点")
                            .OnClick([env, scanned_aps, status_msg, is_error]() {
                                if (env.device_store && env.device_store->scan_wifi()) {
                                    scanned_aps = env.device_store->state().scanned_wifi;
                                    is_error = false;
                                    status_msg = scanned_aps.Get().empty()
                                        ? "没有发现附近的热点，可以手动输入 Wi-Fi 名称。"
                                        : "选一个热点，即可填入 Wi-Fi 名称。";
                                } else {
                                    is_error = true;
                                    status_msg = env.device_store ? env.device_store->last_error()
                                                                  : "扫描热点失败";
                                }
                            }),
                    },
                    std::move(ap_results),
                    Widgets::SecretField(
                        "Wi-Fi 密码",
                        wifi_pass.Get(),
                        initial.config.wifi_pass_set,
                        [wifi_pass](const TextEditingValue &v) { wifi_pass = v; }),
                }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch))),

            Widgets::SectionCard(
                "AI",
                "对话后端",
                Core::Theme::LAVENDER_SOFT,
                Column{
                    Row {
                        Column {
                            Text("使用 AstrBot", TextRole::Title)
                                .With(FontSize(14.0F), Foreground(Core::Theme::TEXT_PRIMARY)),
                            Text(use_astrbot.Get() ? "通过 WebSocket 接入 AstrBot"
                                                   : "直连 OpenAI 兼容模型",
                                 TextRole::Label)
                                .With(FontSize(12.0F), Foreground(Core::Theme::TEXT_SECONDARY)),
                        }.With(Spacing(3.0F), Grow()),
                        Switch(use_astrbot)
                            .OnChanged([use_astrbot](bool v) { use_astrbot = v; })
                            .With(Semantics{.label = "使用 AstrBot"}),
                    }.With(
                        Padding(10.0F),
                        Spacing(8.0F),
                        CrossAlign(CrossAxisAlignment::Center),
                        Background(Core::Theme::LAVENDER_SOFT),
                        CornerRadius(14.0F)
                    ),
                    use_astrbot.Get()
                        ? View(Column{
                              Widgets::LabeledField(
                                  "AstrBot WebSocket 地址",
                                  ab_ws_url.Get(),
                                  "ws://192.168.1.10:8765",
                                  [ab_ws_url](const TextEditingValue &v) { ab_ws_url = v; }),
                              Widgets::SecretField(
                                  "AstrBot 鉴权 Token",
                                  ab_token.Get(),
                                  initial.config.ab_token_set,
                                  [ab_token](const TextEditingValue &v) { ab_token = v; }),
                          }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                        : View(Column{
                              Widgets::LabeledField(
                                  "LLM Base URL",
                                  llm_url.Get(),
                                  "https://api.deepseek.com",
                                  [llm_url](const TextEditingValue &v) { llm_url = v; }),
                              Widgets::SecretField(
                                  "LLM API Key",
                                  llm_key.Get(),
                                  initial.config.llm_api_key_set,
                                  [llm_key](const TextEditingValue &v) { llm_key = v; }),
                              Widgets::LabeledField(
                                  "LLM 模型",
                                  llm_model.Get(),
                                  "deepseek-chat",
                                  [llm_model](const TextEditingValue &v) { llm_model = v; }),
                          }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch))),
                }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch))),
        }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch)).Key("network");
    } else if (active_tab.Get() == ConfigTab::Voice) {
        tab_content = Column{
            Widgets::SectionCard(
                "STT",
                "语音识别配置",
                Core::Theme::BUTTER_SOFT,
                Column{
                    Widgets::LabeledField(
                        "STT Base URL",
                        stt_url.Get(),
                        "https://api.openai.com/v1",
                        [stt_url](const TextEditingValue &v) { stt_url = v; }),
                    Widgets::SecretField(
                        "STT API Key",
                        stt_key.Get(),
                        initial.config.stt_api_key_set,
                        [stt_key](const TextEditingValue &v) { stt_key = v; }),
                    Widgets::LabeledField(
                        "STT 模型",
                        stt_model.Get(),
                        "whisper-1",
                        [stt_model](const TextEditingValue &v) { stt_model = v; }),
                }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch))),

            Widgets::SectionCard(
                "TTS",
                "语音合成与音色",
                Core::Theme::PRIMARY_SOFT,
                Column{
                    Widgets::LabeledField(
                        "TTS Base URL",
                        tts_url.Get(),
                        "https://api.xiaomimimo.com/v1",
                        [tts_url](const TextEditingValue &v) { tts_url = v; }),
                    Widgets::SecretField(
                        "TTS API Key",
                        tts_key.Get(),
                        initial.config.tts_api_key_set,
                        [tts_key](const TextEditingValue &v) { tts_key = v; }),
                    Widgets::LabeledField(
                        "TTS 模型",
                        tts_model.Get(),
                        "mimo-v2.5-tts-voicedesign",
                        [tts_model](const TextEditingValue &v) { tts_model = v; }),
                    Widgets::LabeledField(
                        "音色名称",
                        tts_voice.Get(),
                        "留空用 voicedesign，或填 苏打 / 冰糖",
                        [tts_voice](const TextEditingValue &v) { tts_voice = v; }),
                }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch))),
        }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch)).Key("voice");
    } else {
        tab_content = Column{
            Widgets::SectionCard(
                "音量",
                "扬声器与增益",
                Core::Theme::PRIMARY_SOFT,
                Column{
                    Row{
                        Text("初始音量", TextRole::Body)
                            .With(Foreground(Core::Theme::TEXT_PRIMARY), Grow()),
                        Widgets::PillBadge(
                            std::to_string(static_cast<int>(std::lround(spk_volume.Get()))) + "%",
                            Core::Theme::PRIMARY_SOFT,
                            Core::Theme::PRIMARY),
                    }.With(CrossAlign(CrossAxisAlignment::Center)),
                    Slider(spk_volume)
                        .Range(0.0F, 100.0F)
                        .Step(5.0F)
                        .OnChanged([spk_volume](float v) { spk_volume = v; })
                        .With(Semantics{.label = "初始音量"}),
                    Divider(),
                    Row{
                        Text("软件增益", TextRole::Body)
                            .With(Foreground(Core::Theme::TEXT_PRIMARY), Grow()),
                        Widgets::PillBadge(
                            std::to_string(static_cast<int>(std::lround(spk_gain.Get() * 10.0F)) / 10) +
                                "." +
                                std::to_string(static_cast<int>(std::lround(spk_gain.Get() * 10.0F)) % 10) +
                                "x",
                            Core::Theme::BUTTER_SOFT),
                    }.With(CrossAlign(CrossAxisAlignment::Center)),
                    Slider(spk_gain)
                        .Range(0.5F, 3.0F)
                        .Step(0.1F)
                        .OnChanged([spk_gain](float v) { spk_gain = v; })
                        .With(Semantics{.label = "软件增益"}),
                }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch))),

            Widgets::SectionCard(
                "重置",
                "设备维护",
                Core::Theme::DANGER_SOFT,
                Column{
                    Text("清空用户网络与接口配置并重新进入蓝牙配网模式（保留出厂信息）。")
                        .With(Foreground(Core::Theme::TEXT_SECONDARY)),
                    Button("重置用户配置")
                        .OnClick([env, on_back, status_msg, is_error]() {
                            if (env.device_store && env.device_store->reset_config(true)) {
                                if (on_back) {
                                    on_back();
                                }
                            } else {
                                is_error = true;
                                status_msg = "重置失败";
                            }
                        })
                        .With(
                            Frame{.min_height = 44.0F},
                            Background(Core::Theme::DANGER_SOFT),
                            Foreground(Core::Theme::DANGER),
                            CornerRadius(14.0F)
                        ),
                }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch))),
        }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch)).Key("audio");
    }

    Views notice;
    if (!status_msg.Get().empty()) {
        notice.Add(Widgets::StatusBanner(status_msg.Get(), is_error.Get()));
    }

    return Widgets::Page(Column {
        Widgets::PageHeader("设备设置", Widgets::QuietButton("返回").OnClick([env, on_back]() {
            if (env.device_store) {
                env.device_store->disconnect();
            }
            if (on_back) {
                on_back();
            }
        })),
        Widgets::PageBody(Column {
            device_card,
            tab_bar,
            tab_content,
        }),
        Widgets::ActionDock(Column {
            std::move(notice),
            Checkbox("保存后重启米诺", reboot_after_save)
                .OnChanged([reboot_after_save](bool v) { reboot_after_save = v; })
                .With(FontSize(13.0F)),
            Widgets::PrimaryButton("保存到米诺").OnClick(on_save),
        }),
    });
}

} // namespace Milo::Features::Config
