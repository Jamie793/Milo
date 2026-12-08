#include "milo_ui.hpp"

#include <string>
#include <utility>
#include <variant>

#include "lvgl.h"

#include "core/device/device_service.hpp"
#include "features/config/config_contract.hpp"
#include "features/config/config_page.hpp"
#include "features/config/config_view_model.hpp"
#include "features/home/home_contract.hpp"
#include "features/home/home_page.hpp"
#include "features/home/home_view_model.hpp"

namespace UI {

namespace {

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};
template <class... Ts>
Overloaded(Ts...) -> Overloaded<Ts...>;

} // namespace

struct App::Impl {
    BSP::Display &display;
    AppCallbacks callbacks;
    Core::Device::DeviceService device_service;

    // Persistent HomeViewModel preserves HomeState across page switches
    Features::Home::HomeViewModel home_vm;
    std::unique_ptr<Features::Home::HomePage> home_page;

    std::unique_ptr<Features::Config::ConfigViewModel> config_vm;
    std::unique_ptr<Features::Config::ConfigPage> config_page;

    Impl(BSP::Display &disp, AppCallbacks cbs) noexcept
        : display(disp), callbacks(std::move(cbs)), home_vm(device_service)
    {
        home_vm.observe_effect([this](const Features::Home::HomeEffect &effect) {
            std::visit(
                Overloaded{
                    [this](const Features::Home::NavigateToConfig &) {
                        lv_async_call(&Impl::async_open_config_from_home, this);
                    },
                },
                effect);
        });
    }

    void clear_active_views()
    {
        home_vm.observe_state(nullptr);
        if (config_vm) {
            config_vm->observe_state(nullptr);
            config_vm->observe_effect(nullptr);
        }
        config_page.reset();
        config_vm.reset();
        home_page.reset();
        if (lv_obj_t *scr = lv_screen_active(); scr != nullptr) {
            lv_obj_clean(scr);
        }
    }

    void mount_home_locked()
    {
        clear_active_views();
        lv_obj_t *scr = lv_screen_active();
        if (scr == nullptr) {
            return;
        }

        home_vm.dispatch(Features::Home::HomeIntent{Features::Home::LoadHomeInfo{}});
        home_page = std::make_unique<Features::Home::HomePage>();
        home_page->build(scr, home_vm);
    }

    void mount_config_locked(bool allow_back,
                             std::string_view initial_notice,
                             bool notice_is_error)
    {
        clear_active_views();
        lv_obj_t *scr = lv_screen_active();
        if (scr == nullptr) {
            return;
        }

        config_vm = std::make_unique<Features::Config::ConfigViewModel>(device_service);
        config_vm->observe_effect([this](const Features::Config::ConfigEffect &effect) {
            std::visit(
                Overloaded{
                    [this](const Features::Config::NavigateBackToHome &) {
                        lv_async_call(&Impl::async_back_to_home, this);
                    },
                    [this](const Features::Config::ApplyConfigLive &) {
                        if (callbacks.on_config_saved) {
                            callbacks.on_config_saved();
                        }
                    },
                    [this](const Features::Config::ResetConfigLive &) {
                        if (callbacks.on_config_reset) {
                            callbacks.on_config_reset();
                        }
                    },
                },
                effect);
        });
        config_vm->dispatch(Features::Config::ConfigIntent{Features::Config::InitConfig{
            .allow_back = allow_back,
            .initial_notice = std::string{initial_notice},
            .notice_is_error = notice_is_error,
        }});

        config_page = std::make_unique<Features::Config::ConfigPage>();
        config_page->build(scr, *config_vm);
    }

    static void async_open_config_from_home(void *arg)
    {
        auto *self = static_cast<Impl *>(arg);
        if (self != nullptr) {
            self->mount_config_locked(true, {}, false);
        }
    }

    static void async_back_to_home(void *arg)
    {
        auto *self = static_cast<Impl *>(arg);
        if (self != nullptr) {
            self->mount_home_locked();
        }
    }
};

App::App(BSP::Display &display, AppCallbacks callbacks)
    : impl_(std::make_unique<Impl>(display, std::move(callbacks)))
{
}

App::~App()
{
    if (!impl_) {
        return;
    }
    BSP::DisplayLockGuard guard(impl_->display);
    if (guard) {
        impl_->clear_active_views();
    }
}

void App::set_callbacks(AppCallbacks callbacks)
{
    if (!impl_) {
        return;
    }
    BSP::DisplayLockGuard guard(impl_->display);
    if (guard) {
        impl_->callbacks = std::move(callbacks);
    }
}

void App::show_home(std::string_view status_text, std::string_view badge_text)
{
    if (!impl_ || !impl_->display.is_initialized()) {
        return;
    }
    BSP::DisplayLockGuard guard(impl_->display);
    if (!guard) {
        return;
    }

    impl_->home_vm.dispatch(Features::Home::HomeIntent{Features::Home::UpdateHomeStatus{
        .status_text = std::string{status_text},
        .badge_text = std::string{badge_text},
    }});
    impl_->mount_home_locked();
}

void App::set_home_status(std::string_view status_text, std::string_view badge_text)
{
    if (!impl_ || !impl_->display.is_initialized()) {
        return;
    }
    BSP::DisplayLockGuard guard(impl_->display);
    if (!guard) {
        return;
    }

    impl_->home_vm.dispatch(Features::Home::HomeIntent{Features::Home::UpdateHomeStatus{
        .status_text = std::string{status_text},
        .badge_text = std::string{badge_text},
    }});
}

void App::show_config(bool allow_back,
                      std::string_view initial_notice,
                      bool notice_is_error)
{
    if (!impl_ || !impl_->display.is_initialized()) {
        return;
    }
    BSP::DisplayLockGuard guard(impl_->display);
    if (!guard) {
        return;
    }

    impl_->mount_config_locked(allow_back, initial_notice, notice_is_error);
}

} // namespace UI
