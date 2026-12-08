#include "pal_native/cold_endpoint_policy.hpp"
#include "pal_native/model_registry.hpp"
#include "binding_descriptor.hpp"
#include "endpoint_policy_inventory.hpp"

namespace pal::native_v1::model {
struct ColdEndpointInspector {
  static ColdEndpointPolicyOutcome inspect(endpoints::Row row, HostEndpointPolicyQuery deployment) noexcept {
    // The candidate must be a logical declaration, not an override of the
    // trusted image roster or a request to mount an arbitrary path.
    if(!deployment.declared_transport || !deployment.selections.empty()) return ColdEndpointPolicyFault{HostEndpointPolicyCode::deployment};
    auto declarations = endpoints::decode_declarations(endpoints::Inventory{settings::Code::ok, 0, {}, {std::move(row)}});
    Registry images;
    // Exactly the resident's compiler and descriptor validators. No secret
    // owner exists in this offline inspection; optional paid-access effects
    // are not admitted. Runtime binding still proves actual access.
    auto inspected = compile_endpoint_policies(
        std::move(declarations), std::move(deployment), false,
        [&images](HostBindingPolicyQuery query) {
          auto shape = query.query.shape;
          return validate_binding_descriptor(images.describe_binding(std::move(query.image), std::move(query.query), std::move(query.expected_image)),
                                             std::move(shape));
        },
        [&images](ColdImageArtifact shape, ColdImageArtifact strategy) {
          return images.validate_shape_strategy(std::move(shape.path), std::move(shape.identity), std::move(strategy.path), std::move(strategy.identity));
        });
    auto close = images.shutdown();
    if(!inspected) return ColdEndpointPolicyFault{inspected.code, inspected.field, inspected.image_status, close};
    if(!close) return ColdEndpointPolicyFault{HostEndpointPolicyCode::closed, {}, {}, close};
    if(inspected.rows.size() != 1) return ColdEndpointPolicyFault{HostEndpointPolicyCode::declaration, {}, {}, close};
    return ColdEndpointAdmission(std::move(inspected.rows.front().declaration.persisted));
  }
};
ColdEndpointPolicyOutcome inspect_cold_endpoint(endpoints::Row row, HostEndpointPolicyQuery deployment) noexcept {
  return ColdEndpointInspector::inspect(std::move(row), std::move(deployment));
}
}
