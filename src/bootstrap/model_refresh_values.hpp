#pragma once
#include "pal_native/port.hpp"
#include "pal_native/model_host_values.hpp"
#include <lease/lease.hpp>

namespace pal::native_v1::bootstrap {
// The trusted startup source describes only a candidate catalogue. It
// does not own endpoint publication or mutable runtime configuration.
enum class HumanRefreshSourceError { unavailable, invalid_deployment, changed_composition };
using HumanRefreshSourceRead =
    std::variant<model::HostEndpointPolicyQuery, HumanRefreshSourceError>;
class HumanModelRefreshSource {
    using Self = HumanModelRefreshSource;
    struct Operations {
        HumanRefreshSourceRead (*read)(Self const*);
        void (*destroy)(Self*) noexcept;
    };
    Operations const* const ops_;
    template <class, class> friend class port::Instance;
    friend struct port::Release<Self>;
    explicit HumanModelRefreshSource(Operations const* ops) noexcept : ops_(ops) {}
    ~HumanModelRefreshSource() = default;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        return {.read = Box::template method<&Impl::read>(), .destroy = Box::destroy};
    }

  public:
    HumanModelRefreshSource(HumanModelRefreshSource const&) = delete;
    HumanModelRefreshSource& operator=(HumanModelRefreshSource const&) = delete;
    HumanRefreshSourceRead read() const {
        return ops_->read(this);
    }
};
// Its unique host owner remains alive until the physical FF receipt.
using HumanRefreshSourceAccess =
    lease::access::shared_access<HumanModelRefreshSource const, lease::access::shared>;
struct RefreshSourceReadRequest {
    HumanRefreshSourceAccess source;
};
struct RefreshSourceObserved {
    HumanRefreshSourceRead value;
};
}
