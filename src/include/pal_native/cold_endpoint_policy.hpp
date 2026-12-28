#pragma once
#include "pal_native/model_host_values.hpp"
#include "transfer.hpp"

namespace pal::native_v1::model {
// Offline declaration admission through the actual selected assembly and
// shape/strategy descriptor. No mounted endpoint, credential authority,
// provider submission or runtime generation is created.
struct ColdEndpointPolicyFault {
    HostEndpointPolicyCode code;
    endpoints::DeclarationField field{};
    RegistryStatus image{};
    RegistryJoin close{};
};
class ColdEndpointAdmission {
    endpoints::Row row_;
    explicit ColdEndpointAdmission(endpoints::Row row) : row_(transfer::move(row)) {}
    friend struct ColdEndpointInspector;

  public:
    ColdEndpointAdmission(ColdEndpointAdmission const&) = delete;
    ColdEndpointAdmission& operator=(ColdEndpointAdmission const&) = delete;
    ColdEndpointAdmission(ColdEndpointAdmission&&) noexcept = default;
    ColdEndpointAdmission& operator=(ColdEndpointAdmission&&) noexcept = delete;
    [[nodiscard]] endpoints::Row take() && noexcept {
        return std::exchange(row_, {});
    }
};
// A read-only transition contains the exact canonical source and admitted
// successor, plus the affected old replay identities. It grants no storage
// write authority; retained history must be checked by its owner.
struct ColdEndpointTransition {
    endpoints::Row source;
    ColdEndpointAdmission target;
    bool route_changed;
    std::vector<std::string> affected;
};
using ColdEndpointTransitionOutcome = std::variant<ColdEndpointTransition, ColdEndpointPolicyFault>;
#if defined(__GNUC__) || defined(__clang__)
[[gnu::visibility("default")]]
#endif
[[nodiscard]] ColdEndpointTransitionOutcome
inspect_cold_endpoint_transition(endpoints::Row source, endpoints::Row target,
                                 HostEndpointPolicyQuery deployment) noexcept;
using ColdEndpointPolicyOutcome = std::variant<ColdEndpointAdmission, ColdEndpointPolicyFault>;
#if defined(__GNUC__) || defined(__clang__)
[[gnu::visibility("default")]]
#endif
[[nodiscard]] ColdEndpointPolicyOutcome
inspect_cold_endpoint(endpoints::Row row, HostEndpointPolicyQuery deployment) noexcept;
}
