#include <huxerui/huxerui.h>

#include <cstdlib>
#include <memory>
#include <string>

#ifdef __ANDROID__
#include "core/ble/backends/android_ble_backend.hpp"
#else
#include "core/ble/backends/mock_ble_backend.hpp"
#endif
#include "core/ble/ble_service.hpp"
#include "core/device/device_service.hpp"
#include "core/device/device_store.hpp"
#include "core/theme/milo_theme.hpp"
#include "features/config/config_page.hpp"
#include "features/scan/scan_page.hpp"
#ifdef MILO_FACTORY_MODE
#include "features/factory/factory_page.hpp"
#endif

using namespace huxerui;

namespace {

enum class Route {
    Scan,
    Config,
    Factory,
};

std::string resolve_saved_devices_path()
{
#ifdef __ANDROID__
    const std::string dir = Milo::Core::Ble::AndroidBleBackend::app_files_dir();
    if (!dir.empty()) {
        return dir + "/saved_devices.tsv";
    }
    return {};
#else
    if (const char *home = std::getenv("HOME"); home && home[0] != '\0') {
        return std::string{home} + "/.local/share/milo_app/saved_devices.tsv";
    }
    return "/tmp/milo_app_saved_devices.tsv";
#endif
}

Milo::Core::Device::AppEnvironment create_environment()
{
#ifdef __ANDROID__
    auto transport = std::make_shared<Milo::Core::Ble::AndroidBleBackend>();
#else
    auto transport = std::make_shared<Milo::Core::Ble::MockBleBackend>();
#endif
    auto ble = std::make_shared<Milo::Core::Ble::BleService>(transport);
    auto dev_svc = std::make_shared<Milo::Core::Device::DeviceService>(ble);
    auto store = std::make_shared<Milo::Core::Device::DeviceStore>(
        dev_svc, resolve_saved_devices_path());
    return {.ble = std::move(ble), .device_store = std::move(store)};
}

std::function<void()> make_factory_opener(std::function<void()> navigate_to_factory)
{
#ifdef MILO_FACTORY_MODE
    return navigate_to_factory;
#else
    (void)navigate_to_factory;
    return nullptr;
#endif
}

View render_factory_or_fallback(std::function<void()> on_back)
{
#ifdef MILO_FACTORY_MODE
    return Milo::Features::Factory::FactoryPage(std::move(on_back));
#else
    (void)on_back;
    return Milo::Features::Scan::ScanPage(nullptr);
#endif
}

[[huxerui::composable]]
View RootContent()
{
    auto route = UseState(Route::Scan);
    auto scan_notice = UseState(std::string{});

    auto clear_notice = [scan_notice]() { scan_notice = std::string{}; };
    auto go_config = [route, scan_notice]() {
        scan_notice = std::string{};
        route = Route::Config;
    };

    switch (route.Get()) {
    case Route::Scan:
        return Milo::Features::Scan::ScanPage(go_config, scan_notice.Get(), clear_notice);
    case Route::Config:
        return Milo::Features::Config::ConfigPage(
            [route, scan_notice](std::string notice) {
                scan_notice = std::move(notice);
                route = Route::Scan;
            },
            make_factory_opener([route]() { route = Route::Factory; }));
    case Route::Factory:
        return render_factory_or_fallback([route]() { route = Route::Config; });
    }
    return Milo::Features::Scan::ScanPage(go_config, scan_notice.Get(), clear_notice);
}

[[huxerui::composable]]
View App()
{
    static const auto env = create_environment();
    static const auto milo_theme = Milo::Core::Theme::build_milo_theme();
    return Theme(milo_theme, ProvideEnvironment(env, RootContent()));
}

} // namespace

const Application application{
    App,
    {.window = {
        .title = "Milo 米诺",
        .initial_size = {448.0F, 744.0F},
        .minimum_size = Size{320.0F, 420.0F},
    }},
};

#if !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
int main()
{
    return huxerui::RunApplication();
}
#endif
