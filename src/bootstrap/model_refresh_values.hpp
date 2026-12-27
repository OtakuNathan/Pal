#pragma once
#include "pal_native/model_host_values.hpp"
#include <lease/lease.hpp>

namespace pal::native_v1::bootstrap {
// The trusted startup source describes only a candidate catalogue. It
// does not own endpoint publication or mutable runtime configuration.
enum class HumanRefreshSourceError { unavailable, invalid_deployment, changed_composition };
using HumanRefreshSourceRead =
    std::variant<model::HostEndpointPolicyQuery, HumanRefreshSourceError>;
class HumanModelRefreshSource {
  public:
    virtual ~HumanModelRefreshSource() = default;
    [[nodiscard]] virtual HumanRefreshSourceRead read() const = 0;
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
