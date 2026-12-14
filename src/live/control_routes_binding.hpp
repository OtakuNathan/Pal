#pragma once
#include "../control/route_registry.hpp"
#include "../control/panel_projection.hpp"
namespace portal::pal_live {
class HumanControlRoutes {
    using Registry = ::pal::native_v1::control::RouteRegistry;
    using Code = ::pal::native_v1::execution::GateCode;
    Registry registry_;
    const bool valid_;

  public:
    explicit HumanControlRoutes(unsigned version) : valid_(version == 2) {}
    ::pal::native_v1::control::Published install(::pal::native_v1::control::Contribution value) {
        if (!valid_)
            return {Code::invalid};
        return registry_.install(std::move(value));
    }
    ::pal::native_v1::control::Published withdraw(::pal::native_v1::control::MountNumber mount) {
        if (!valid_)
            return {Code::invalid};
        return registry_.withdraw(mount.value);
    }
    ::pal::native_v1::control::RoutePin resolve(::pal::native_v1::control::RouteQuery value) const {
        if (!valid_)
            return {Code::invalid};
        return registry_.resolve(std::move(value));
    }
    bool matches(::pal::native_v1::control::ExactRoute value) const {
        return valid_ && registry_.matches(std::move(value));
    }
    ::pal::native_v1::control::PanelProjection
    project_panel(::pal::native_v1::control::PanelRows value) const {
        return ::pal::native_v1::control::project_panel(std::move(value));
    }
    ::pal::native_v1::control::RegistryStatus status() const {
        return valid_ ? registry_.status() : ::pal::native_v1::control::RegistryStatus{};
    }
    ::pal::native_v1::control::CommandCatalogue command_catalogue() const {
        return valid_ ? registry_.command_catalogue()
                      : ::pal::native_v1::control::CommandCatalogue{};
    }
};
}
