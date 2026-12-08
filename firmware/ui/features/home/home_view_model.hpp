#pragma once

#include "core/device/device_service.hpp"
#include "core/udf/view_model.hpp"
#include "features/home/home_contract.hpp"

namespace UI::Features::Home {

class HomeViewModel final : public Core::Udf::ViewModel<HomeState, HomeIntent, HomeEffect> {
public:
    explicit HomeViewModel(const Core::Device::DeviceService &service) noexcept;

    void dispatch(const HomeIntent &intent) override;

private:
    const Core::Device::DeviceService &service_;
};

} // namespace UI::Features::Home
