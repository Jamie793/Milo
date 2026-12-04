#include "features/config/config_page.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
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

constexpr std::string_view MIMO_DEFAULT_BASE_URL = "https://api.xiaomimimo.com/v1";
constexpr std::string_view MIMO_MODEL_VOICE_DESIGN = "mimo-v2.5-tts-voicedesign";
constexpr std::string_view MIMO_MODEL_PRESET = "mimo-v2.5-tts";

struct MimoPresetVoice {
    const char *id;
    const char *label;
};

constexpr std::array<MimoPresetVoice, 9> MIMO_PRESET_VOICES{{
    {"mimo_default", "默认"},
    {"冰糖", "冰糖 · 女"},
    {"茉莉", "茉莉 · 女"},
    {"苏打", "苏打 · 男"},
    {"白桦", "白桦 · 男"},
    {"Mia", "Mia · EN"},
    {"Chloe", "Chloe · EN"},
    {"Milo", "Milo · EN"},
    {"Dean", "Dean · EN"},
}};

[[nodiscard]] bool is_mimo_voice_design(std::string_view model) noexcept
{
    return model.empty() || model.find("voicedesign") != std::string_view::npos ||
           model.find("VoiceDesign") != std::string_view::npos;
}

} // namespace

[[huxerui::composable]]
View ConfigPage(std::function<void(std::string notice)> on_back,
                std::function<void()> on_open_factory)
{
    const auto &env = UseEnvironment<Core::Device::AppEnvironment>();
    const auto tasks = UseTaskScope();
    const auto dialogs = UseDialog();
    static const Core::Device::DeviceState empty_state;
    const auto& initial = env.device_store ? env.device_store->state() : empty_state;

    auto active_tab = UseState(ConfigTab::Network);
    auto wifi_ssid = UseState(TextEditingValue::FromText(initial.config.wifi_ssid));
    auto wifi_pass = UseState(TextEditingValue::FromText(initial.config.wifi_pass));
    auto scanned_aps = UseState(std::vector<Core::Device::WifiAp>{});
    auto scanning_wifi = UseState(false);
    auto resetting = UseState(false);

    auto use_astrbot = UseState(initial.config.use_astrbot);
    auto ab_ws_url = UseState(TextEditingValue::FromText(initial.config.ab_ws_url));
    auto ab_token = UseState(TextEditingValue::FromText(initial.config.ab_token));

    auto stt_url = UseState(TextEditingValue::FromText(initial.config.stt_base_url));
    auto stt_key = UseState(TextEditingValue::FromText(initial.config.stt_api_key));
    auto stt_model = UseState(TextEditingValue::FromText(initial.config.stt_model));

    auto tts_url = UseState(TextEditingValue::FromText(
        initial.config.tts_base_url.empty() ? std::string{MIMO_DEFAULT_BASE_URL}
                                            : initial.config.tts_base_url));
    auto tts_key = UseState(TextEditingValue::FromText(initial.config.tts_api_key));
    auto tts_model = UseState(
        initial.config.tts_model.empty() ? std::string{MIMO_MODEL_VOICE_DESIGN}
                                         : initial.config.tts_model);
    auto tts_voice_prompt = UseState(TextEditingValue::FromText(initial.config.tts_voice_prompt));
    auto tts_voice = UseState(
        initial.config.tts_voice.empty() ? std::string{"mimo_default"} : initial.config.tts_voice);
    auto tts_optimize_text_preview = UseState(initial.config.tts_optimize_text_preview);

    auto llm_url = UseState(TextEditingValue::FromText(initial.config.llm_base_url));
    auto llm_key = UseState(TextEditingValue::FromText(initial.config.llm_api_key));
    auto llm_model = UseState(TextEditingValue::FromText(initial.config.llm_model));

    auto spk_volume = UseState(static_cast<float>(initial.config.spk_volume));
    auto spk_gain = UseState(static_cast<float>(initial.config.spk_gain));

    auto reboot_after_save = UseState(true);
    auto status_msg = UseState(std::string{});
    auto is_error = UseState(false);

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
        draft.tts_model = tts_model.Get();
        draft.tts_voice_prompt = tts_voice_prompt.Get().text;
        draft.tts_voice = tts_voice.Get();
        draft.tts_optimize_text_preview = tts_optimize_text_preview.Get();
        draft.llm_base_url = llm_url.Get().text;
        draft.llm_api_key = llm_key.Get().text;
        draft.llm_model = llm_model.Get().text;
        draft.spk_volume = static_cast<int>(std::lround(spk_volume.Get()));
        draft.spk_gain = static_cast<double>(spk_gain.Get());

        if (env.device_store->save_diff(draft, reboot_after_save.Get())) {
            is_error = false;
            status_msg = reboot_after_save.Get()
                             ? "配置已保存，米诺正在重启，稍后将自动连网启动。"
                             : "配置已写入米诺。";
            if (reboot_after_save.Get() && on_back) {
                on_back(status_msg.Get());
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
        const bool is_scanning_wifi = scanning_wifi.Get();
        Views scan_spinner;
        if (is_scanning_wifi) {
            scan_spinner.Add(ProgressCircle().With(Frame{.width = 18.0F, .height = 18.0F}));
        }
        tab_content = Column{
            Widgets::SectionCard(
                "Wi-Fi",
                "无线网络配置",
                Core::Theme::MINT_SOFT,
                Column{
                    Column{
                        Text("Wi-Fi 名称 (SSID)", TextRole::Label)
                            .With(FontSize(11.5F), Foreground(Core::Theme::TEXT_SECONDARY)),
                        ComboBox(
                            wifi_ssid.Get(),
                            scanned_aps.Get(),
                            [](const Core::Device::WifiAp &ap) { return StringVariant(ap.ssid); },
                            [](const Core::Device::WifiAp &ap) {
                                return Row{
                                    Text(ap.ssid, TextRole::Body)
                                        .LineLimit(1)
                                        .Overflow(TextOverflow::Ellipsis)
                                        .With(FontSize(13.0F),
                                              Foreground(Core::Theme::TEXT_PRIMARY),
                                              Grow()),
                                    Text::Format(TextRole::Label, "{} dBm", ap.rssi)
                                        .With(FontSize(11.5F),
                                              Foreground(ap.rssi < -75
                                                             ? Core::Theme::TEXT_SECONDARY
                                                             : Core::Theme::MINT)),
                                }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
                            })
                            .Variant(TextFieldVariant::Outlined)
                            .Placeholder("输入或点击下拉选择热点")
                            .EmptyContent([]() {
                                return Text("暂无热点，请先点击下方扫描 Wi-Fi 热点", TextRole::Label)
                                    .With(Padding(10.0F),
                                          FontSize(12.0F),
                                          Foreground(Core::Theme::TEXT_SECONDARY));
                            })
                            .OnChanged([wifi_ssid](const TextEditingValue &v) { wifi_ssid = v; })
                            .OnSelected([wifi_ssid](std::size_t, const TextEditingValue &v) {
                                wifi_ssid = v;
                            })
                            .With(FontSize(12.5F)),
                    }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                    Row {
                        Widgets::QuietButton(is_scanning_wifi ? "正在扫描热点…" : "扫描 Wi-Fi 热点")
                            .OnClick([tasks, store = env.device_store, scanned_aps, scanning_wifi,
                                      status_msg, is_error]() {
                                if (scanning_wifi.Get()) {
                                    return;
                                }
                                if (!store) {
                                    is_error = true;
                                    status_msg = "扫描热点失败";
                                    return;
                                }
                                scanning_wifi = true;
                                is_error = false;
                                status_msg = "正在扫描周边 Wi-Fi 热点…";
                                tasks.Launch([store, scanned_aps, scanning_wifi, status_msg,
                                              is_error]() -> Task<void> {
                                    const bool ok = co_await RunWorker([store]() {
                                        return store->scan_wifi();
                                    });
                                    scanning_wifi = false;
                                    if (ok) {
                                        const auto aps = store->state().scanned_wifi;
                                        scanned_aps = aps;
                                        is_error = false;
                                        status_msg = aps.empty()
                                            ? "没有发现附近的热点，可以手动输入 Wi-Fi 名称。"
                                            : "已发现 " + std::to_string(aps.size()) +
                                                  " 个热点，请点击上方输入框下拉选择。";
                                    } else {
                                        is_error = true;
                                        status_msg = store->last_error().empty()
                                            ? "扫描热点失败"
                                            : store->last_error();
                                    }
                                });
                            })
                            .With(Enabled{!is_scanning_wifi}),
                        std::move(scan_spinner),
                    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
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
                "ASR",
                "语音识别配置",
                Core::Theme::BUTTER_SOFT,
                Column{
                    Widgets::LabeledField(
                        "ASR Base URL",
                        stt_url.Get(),
                        "https://api.xiaomimimo.com/v1",
                        [stt_url](const TextEditingValue &v) { stt_url = v; }),
                    Widgets::SecretField(
                        "ASR API Key",
                        stt_key.Get(),
                        initial.config.stt_api_key_set,
                        [stt_key](const TextEditingValue &v) { stt_key = v; }),
                    Widgets::LabeledField(
                        "ASR 模型",
                        stt_model.Get(),
                        "mimo-v2.5-asr",
                        [stt_model](const TextEditingValue &v) { stt_model = v; }),
                }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch))),

            Widgets::SectionCard(
                "MiMo TTS",
                "小米 MiMo 语音合成",
                Core::Theme::PRIMARY_SOFT,
                Column{
                    Widgets::LabeledField(
                        "MiMo Base URL",
                        tts_url.Get(),
                        std::string{MIMO_DEFAULT_BASE_URL},
                        [tts_url](const TextEditingValue &v) { tts_url = v; }),
                    Widgets::SecretField(
                        "MiMo API Key",
                        tts_key.Get(),
                        initial.config.tts_api_key_set,
                        [tts_key](const TextEditingValue &v) { tts_key = v; }),
                    Column{
                        Text("MiMo 模型", TextRole::Label)
                            .With(FontSize(11.5F), Foreground(Core::Theme::TEXT_SECONDARY)),
                        Flow{
                            Chip("音色设计 · voicedesign", is_mimo_voice_design(tts_model.Get()))
                                .OnChanged([tts_model](bool) {
                                    tts_model = std::string{MIMO_MODEL_VOICE_DESIGN};
                                })
                                .With(Frame{.min_height = 38.0F}, FontSize(12.5F)),
                            Chip("预置音色 · mimo-v2.5-tts", !is_mimo_voice_design(tts_model.Get()))
                                .OnChanged([tts_model](bool) {
                                    tts_model = std::string{MIMO_MODEL_PRESET};
                                })
                                .With(Frame{.min_height = 38.0F}, FontSize(12.5F)),
                        }.With(Spacing(6.0F)),
                    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                    is_mimo_voice_design(tts_model.Get())
                        ? View(Column{
                              Widgets::LabeledField(
                                  "音色设计提示词 (messages[user])",
                                  tts_voice_prompt.Get(),
                                  "描述年龄、声线、语速与情绪，留空用米诺默认",
                                  [tts_voice_prompt](const TextEditingValue &v) {
                                      tts_voice_prompt = v;
                                  }),
                              Row {
                                  Column {
                                      Text("智能文本润色", TextRole::Title)
                                          .With(FontSize(14.0F),
                                                Foreground(Core::Theme::TEXT_PRIMARY)),
                                      Text("开启 audio.optimize_text_preview（仅 voicedesign 支持）",
                                           TextRole::Label)
                                          .With(FontSize(12.0F),
                                                Foreground(Core::Theme::TEXT_SECONDARY)),
                                  }.With(Spacing(3.0F), Grow()),
                                  Switch(tts_optimize_text_preview)
                                      .OnChanged([tts_optimize_text_preview](bool v) {
                                          tts_optimize_text_preview = v;
                                      })
                                      .With(Semantics{.label = "智能文本润色"}),
                              }.With(
                                  Padding(10.0F),
                                  Spacing(8.0F),
                                  CrossAlign(CrossAxisAlignment::Center),
                                  Background(Core::Theme::PRIMARY_SOFT),
                                  CornerRadius(14.0F)
                              ),
                          }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                        : View(Column{
                              Column{
                                  Text("预置音色 (audio.voice)", TextRole::Label)
                                      .With(FontSize(11.5F),
                                            Foreground(Core::Theme::TEXT_SECONDARY)),
                                  Flow{
                                      ForEach(MIMO_PRESET_VOICES, [&](const MimoPresetVoice &v) {
                                          return Chip(v.label, tts_voice.Get() == v.id)
                                              .OnChanged([tts_voice, id = std::string{v.id}](bool) {
                                                  tts_voice = id;
                                              })
                                              .With(Frame{.min_height = 36.0F}, FontSize(12.0F));
                                      }),
                                  }.With(Spacing(6.0F)),
                              }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                              Widgets::LabeledField(
                                  "风格 / 语气提示词（可选，messages[user]）",
                                  tts_voice_prompt.Get(),
                                  "例如：用温柔、轻快且带一点笑意的语气朗读",
                                  [tts_voice_prompt](const TextEditingValue &v) {
                                      tts_voice_prompt = v;
                                  }),
                          }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch))),
                    Row{
                        Widgets::PillBadge("stream: true", Core::Theme::MINT_SOFT, Core::Theme::MINT),
                        Widgets::PillBadge(
                            "format: pcm16 · 24kHz", Core::Theme::BUTTER_SOFT, Core::Theme::TEXT_PRIMARY),
                    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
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
                    Button(resetting.Get() ? "正在重置…" : "重置用户配置")
                        .OnClick([dialogs, tasks, store = env.device_store, on_back, status_msg,
                                  is_error, resetting]() {
                            if (resetting.Get()) {
                                return;
                            }
                            dialogs.Show(
                                "确认重置用户配置？",
                                "将清空 Wi-Fi 与全部语音/模型配置，并重启米诺进入蓝牙配网模式（保留出厂信息）。",
                                "确认重置",
                                "取消",
                                [tasks, store, on_back, status_msg, is_error, resetting]() {
                                    if (resetting.Get()) {
                                        return;
                                    }
                                    if (!store) {
                                        is_error = true;
                                        status_msg = "重置失败";
                                        return;
                                    }
                                    resetting = true;
                                    is_error = false;
                                    status_msg = "正在重置用户配置…";
                                    tasks.Launch([store, on_back, status_msg, is_error,
                                                  resetting]() -> Task<void> {
                                        const bool ok = co_await RunWorker([store]() {
                                            return store->reset_config(true);
                                        });
                                        resetting = false;
                                        if (ok) {
                                            if (on_back) {
                                                on_back("用户配置已重置，米诺正在重启进入配网模式。");
                                            }
                                        } else {
                                            is_error = true;
                                            status_msg = store->last_error().empty()
                                                ? "重置失败"
                                                : store->last_error();
                                        }
                                    });
                                });
                        })
                        .With(
                            Enabled{!resetting.Get()},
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

    std::vector<View> header_actions;
    if (on_open_factory) {
        header_actions.push_back(Widgets::QuietButton("出厂模式").OnClick(on_open_factory));
    }

    return Widgets::Page(Column {
        Widgets::PageHeader(
            "设备设置",
            Widgets::QuietButton("返回").OnClick([env, on_back]() {
                if (env.device_store) {
                    env.device_store->disconnect();
                }
                if (on_back) {
                    on_back({});
                }
            }),
            std::move(header_actions)),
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
