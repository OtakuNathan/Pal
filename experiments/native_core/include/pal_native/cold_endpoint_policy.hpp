#pragma once
#include "pal_native/model_host_values.hpp"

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
  explicit ColdEndpointAdmission(endpoints::Row row) : row_(std::move(row)) {}
  friend struct ColdEndpointInspector;

public:
  ColdEndpointAdmission(ColdEndpointAdmission const&) = delete;
  ColdEndpointAdmission& operator=(ColdEndpointAdmission const&) = delete;
  ColdEndpointAdmission(ColdEndpointAdmission&&) noexcept = default;
  ColdEndpointAdmission& operator=(ColdEndpointAdmission&&) noexcept = default;
  [[nodiscard]] endpoints::Row take() && noexcept { return std::move(row_); }
};
using ColdEndpointPolicyOutcome = std::variant<ColdEndpointAdmission, ColdEndpointPolicyFault>;
#if defined(__GNUC__) || defined(__clang__)
__attribute__((visibility("default")))
#endif
[[nodiscard]] ColdEndpointPolicyOutcome
inspect_cold_endpoint(endpoints::Row row, HostEndpointPolicyQuery deployment) noexcept;
}
