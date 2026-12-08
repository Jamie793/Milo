#include "features/home/home_view_model.hpp"

#include <variant>

namespace UI::Features::Home {

namespace {

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};
template <class... Ts>
Overloaded(Ts...) -> Overloaded<Ts...>;

} // namespace

HomeViewModel::HomeViewModel(const Core::Device::DeviceService &service) noexcept
    : service_(service)
{
}

void HomeViewModel::dispatch(const HomeIntent &intent)
{
    std::visit(
        Overloaded{
            [this](const LoadHomeInfo &) {
                const auto info = service_.load_info();
                reduce([&info](HomeState &s) { s.info = info; });
            },
            [this](const UpdateHomeStatus &u) {
                reduce([&u](HomeState &s) {
                    if (!u.status_text.empty()) {
                        s.status_text = u.status_text;
                    }
                    if (!u.badge_text.empty()) {
                        s.badge_text = u.badge_text;
                    }
                });
            },
            [this](const OpenSettingsClicked &) {
                emit_effect(HomeEffect{NavigateToConfig{}});
            },
        },
        intent);
}

} // namespace UI::Features::Home
