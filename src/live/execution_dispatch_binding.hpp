#pragma once
#include "dispatch_index.hpp"

namespace portal::pal_live {
class ExecutionRoutes {
    using Index = ::pal::native_v1::execution::DispatchIndex;
    using Manifest = ::pal::native_v1::execution::Manifest;
    using Outcome = ::pal::native_v1::execution::Outcome;
    const Index::Build index_;
    const Index* index() const noexcept {
        return std::get_if<Index>(&index_);
    }
    Outcome failure() const noexcept {
        return std::get<Outcome>(index_);
    }

  public:
    explicit ExecutionRoutes(Manifest value) : index_(Index::compile(std::move(value))) {}
    ::pal::native_v1::execution::BuildReceipt build_receipt() const noexcept {
        if (auto* p = index())
            return {{}, p->generation()};
        return {failure(), 0};
    }
    ::pal::native_v1::execution::RouteReceipt resolve(std::string const& alias,
                                                      int intent) const noexcept {
        if (auto* p = index())
            return p->resolve(alias, static_cast<::pal::native_v1::execution::Mode>(intent));
        return {failure()};
    }
    ::pal::native_v1::execution::ModelRouteReceipt
    select_model(std::string const& exact, std::string const& normalized) const noexcept {
        if (auto* p = index())
            return p->select_model(exact, normalized);
        return {{failure()}, ::pal::native_v1::execution::Mode::direct};
    }
    ::pal::native_v1::execution::RouteReceipt model_mode(std::string const& alias) const noexcept {
        if (auto* p = index())
            return {{}, 0, p->model_mode(alias)};
        return {failure()};
    }
    ::pal::native_v1::execution::BindingReceipt binding(std::string const& canonical,
                                                        std::string const& target) const noexcept {
        if (auto* p = index())
            return p->binding(canonical, target);
        return {failure()};
    }
    ::pal::native_v1::execution::CanonicalReceipt canonical(std::string const& alias) const {
        if (auto* p = index())
            return p->canonical(alias);
        return {failure(), {}};
    }
    ::pal::native_v1::execution::TargetsReceipt targets(std::string const& canonical) const {
        if (auto* p = index())
            return p->targets(canonical);
        return {failure(), {}};
    }
};
}
