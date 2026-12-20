#include "pal_native/cold_endpoint_policy.hpp"
#include "pal_native/model_registry.hpp"
#include "binding_descriptor.hpp"
#include "endpoint_policy_inventory.hpp"

namespace pal::native_v1::model {
struct ColdEndpointInspector {
    using PolicyOutcome = std::variant<HostEndpointPolicyRecord, ColdEndpointPolicyFault>;
    static PolicyOutcome compile(endpoints::Row row, HostEndpointPolicyQuery deployment) noexcept {
        // The candidate must be a logical declaration, not an override of the
        // trusted image roster or a request to mount an arbitrary path.
        if (!deployment.declared_transport || !deployment.selections.empty())
            return ColdEndpointPolicyFault{HostEndpointPolicyCode::deployment};
        auto declarations = endpoints::decode_declarations(
            endpoints::Inventory{settings::Code::ok, 0, {}, {std::move(row)}});
        Registry images;
        // Exactly the resident's compiler and descriptor validators. No secret
        // owner exists in this offline inspection; optional paid-access effects
        // are not admitted. Runtime binding still proves actual access.
        auto inspected = compile_endpoint_policies(
            std::move(declarations), std::move(deployment), false,
            [&images](HostBindingPolicyQuery query) {
                auto shape = query.query.shape;
                return validate_binding_descriptor(
                    images.describe_binding(std::move(query.image), std::move(query.query),
                                            std::move(query.expected_image)),
                    std::move(shape));
            },
            [&images](ColdImageArtifact shape, ColdImageArtifact strategy,
                      BindingPolicyQuery facts) {
                return images.resolve_shape_strategy(
                    std::move(shape.path), std::move(shape.identity), std::move(strategy.path),
                    std::move(strategy.identity), std::move(facts));
            });
        auto close = images.shutdown();
        if (!inspected)
            return ColdEndpointPolicyFault{inspected.code, inspected.field, inspected.image_status,
                                           close};
        if (!close)
            return ColdEndpointPolicyFault{HostEndpointPolicyCode::closed, {}, {}, close};
        if (inspected.rows.size() != 1)
            return ColdEndpointPolicyFault{HostEndpointPolicyCode::declaration, {}, {}, close};
        return std::move(inspected.rows.front());
    }
    static ColdEndpointPolicyOutcome inspect(endpoints::Row row,
                                             HostEndpointPolicyQuery deployment) noexcept {
        auto result = compile(std::move(row), std::move(deployment));
        if (auto* fault = std::get_if<ColdEndpointPolicyFault>(&result))
            return std::move(*fault);
        return ColdEndpointAdmission(
            std::move(std::get<HostEndpointPolicyRecord>(result).declaration.persisted));
    }
    // A legacy row has no descriptor to compile. Only allow the first explicit
    // binding, with every other field and opaque capability value preserved.
    static ColdEndpointTransitionOutcome first_binding(endpoints::Row source, endpoints::Row target,
                                                       HostEndpointPolicyQuery deployment,
                                                       ir::JsonObjectMembers old) noexcept {
        auto invalid = ColdEndpointPolicyFault{HostEndpointPolicyCode::declaration,
                                               endpoints::DeclarationField::image};
        auto split = ir::split_json_object_strict(target.capabilities_blob);
        auto* members = std::get_if<ir::JsonObjectMembers>(&split);
        if (!members || members->size() != old.size() + 1)
            return invalid;
        std::map<std::string, std::string> remaining;
        for (auto& member : *members)
            remaining.emplace(std::move(member.key), std::move(member.value));
        if (!remaining.erase("native_model"))
            return invalid;
        for (auto& member : old) {
            auto found = remaining.find(member.key);
            if (found == remaining.end() || found->second != member.value)
                return invalid;
        }
        auto unchanged = target;
        unchanged.capabilities_blob = source.capabilities_blob;
        if (unchanged != source)
            return invalid;
        auto next = compile(std::move(target), std::move(deployment));
        if (auto* fault = std::get_if<ColdEndpointPolicyFault>(&next))
            return std::move(*fault);
        auto bound = std::move(std::get<HostEndpointPolicyRecord>(next).declaration);
        // Without an old replay contract we cannot prove compatibility with
        // any of the old routes, including retained aliases.
        std::vector<std::string> affected{source.endpoint_id};
        auto aliases = bound.request_capabilities.find("replay_endpoint_aliases");
        if (aliases != bound.request_capabilities.end())
            for (auto it = aliases->begin(); it != aliases->end(); ++it)
                if (it.key() != source.endpoint_id)
                    affected.push_back(it.key());
        return ColdEndpointTransition{std::move(source),
                                      ColdEndpointAdmission(std::move(bound.persisted)), true,
                                      std::move(affected)};
    }
    static ColdEndpointTransitionOutcome transition(endpoints::Row source, endpoints::Row target,
                                                    HostEndpointPolicyQuery deployment) noexcept {
        if (source.endpoint_id != target.endpoint_id || source.provider != target.provider ||
            source.model_id != target.model_id)
            return ColdEndpointPolicyFault{HostEndpointPolicyCode::declaration,
                                           endpoints::DeclarationField::identity};
        auto split = ir::split_json_object_strict(source.capabilities_blob);
        auto* members = std::get_if<ir::JsonObjectMembers>(&split);
        if (!members)
            return ColdEndpointPolicyFault{HostEndpointPolicyCode::declaration,
                                           endpoints::DeclarationField::capabilities};
        if (std::ranges::find(*members, "native_model", &ir::JsonObjectMember::key) ==
            members->end())
            return first_binding(std::move(source), std::move(target), std::move(deployment),
                                 std::move(*members));
        auto previous = compile(std::move(source), deployment);
        if (auto* fault = std::get_if<ColdEndpointPolicyFault>(&previous))
            return std::move(*fault);
        auto next = compile(std::move(target), std::move(deployment));
        if (auto* fault = std::get_if<ColdEndpointPolicyFault>(&next))
            return std::move(*fault);
        auto& a = std::get<HostEndpointPolicyRecord>(previous);
        auto& b = std::get<HostEndpointPolicyRecord>(next);
        // These are actual SO facts, not a second list of provider rules.
        auto changed =
            a.replay_origin != b.replay_origin ||
            a.policy.value.cold->history.effort != b.policy.value.cold->history.effort ||
            std::ranges::any_of(a.declaration.levels, [&](auto const& level) {
                return std::ranges::find(b.declaration.levels, level) == b.declaration.levels.end();
            });
        std::vector<std::string> affected;
        if (changed)
            affected.push_back(a.declaration.persisted.endpoint_id);
        auto aliases = a.declaration.request_capabilities.find("replay_endpoint_aliases");
        auto replacement = b.declaration.request_capabilities.find("replay_endpoint_aliases");
        if (aliases != a.declaration.request_capabilities.end()) {
            for (auto it = aliases->begin(); it != aliases->end(); ++it) {
                if (it.key() == a.declaration.persisted.endpoint_id)
                    continue;
                // Removing an authenticated alias is a route change for that old
                // identity even when the primary endpoint's origin is unchanged.
                auto removed = replacement == b.declaration.request_capabilities.end() ||
                               !replacement->contains(it.key()) || replacement->at(it.key()) != *it;
                if (changed || removed)
                    affected.push_back(it.key());
            }
        }
        return ColdEndpointTransition{std::move(a.declaration.persisted),
                                      ColdEndpointAdmission(std::move(b.declaration.persisted)),
                                      !affected.empty(), std::move(affected)};
    }
};
ColdEndpointPolicyOutcome inspect_cold_endpoint(endpoints::Row row,
                                                HostEndpointPolicyQuery deployment) noexcept {
    return ColdEndpointInspector::inspect(std::move(row), std::move(deployment));
}
ColdEndpointTransitionOutcome
inspect_cold_endpoint_transition(endpoints::Row source, endpoints::Row target,
                                 HostEndpointPolicyQuery deployment) noexcept {
    return ColdEndpointInspector::transition(std::move(source), std::move(target),
                                             std::move(deployment));
}
}
