#pragma once
#include "endpoint_policy_inventory.hpp"
#include "replay_catalogue.hpp"
#include "catalogue_facts.hpp"
#include <set>

namespace pal::native_v1::model {
namespace endpoint_catalogue {
inline std::optional<std::string> decimal(std::optional<std::int64_t> value) {
    return value ? std::optional<std::string>(std::to_string(*value)) : std::nullopt;
}
inline std::optional<std::string> presentation_document(std::string source) {
    source = endpoints::declarations::strip(std::move(source));
    if (source.starts_with("\xef\xbb\xbf"))
        source = endpoints::declarations::strip(source.substr(3));
    if (source == "null")
        return "{}";
    if (source.size() < 2 || source.front() != '{' || source.back() != '}')
        return {};
    return source;
}
inline std::optional<std::string> digest(std::string policy,
                                         std::vector<replay::Binding> const& bindings,
                                         std::set<std::string, std::less<>> const& aliases) {
    auto ordered = ir::Json::array();
    for (auto const& row : bindings)
        ordered.push_back(ir::Json::array({row.shape, row.endpoint, row.model}));
    return endpoint_policy::sha256(ir::Json::array({"pal.native.catalogue.binding.v1",
                                                    std::move(policy), std::move(ordered), aliases})
                                       .dump(-1, ' ', true));
}
}
inline std::variant<HostCatalogUpdate, HostEndpointPolicyInventory>
compile_bound_catalogue(HostEndpointPolicyInventory inventory, std::uint64_t expected) {
    using namespace endpoint_catalogue;
    if (!inventory)
        return inventory;
    HostCatalogUpdate result{expected, {}, true};
    result.endpoints.reserve(inventory.rows.size());
    replay_catalogue::Input replay_input;
    replay_input.rows.reserve(inventory.rows.size());
    for (auto const& record : inventory.rows) {
        auto const& declaration = record.declaration;
        auto const& row = declaration.persisted;
        if (!record.policy.value.cold)
            return endpoint_policy::refuse(HostEndpointPolicyCode::policy, row.endpoint_id,
                                           "incomplete native policy inventory");
        auto const& cold = *record.policy.value.cold;
        replay_catalogue::Row facts{
            row.endpoint_id,
            row.model_id,
            row.wire_shape,
            record.replay_origin,
            record.assembly.identity,
            cold.base_url,
            row.auth_kind,
            row.credential_ref,
            cold.access_profile,
            cold.replay_family,
            declaration.image ? std::optional<std::string>(declaration.image->replay_contract)
                              : std::nullopt};
        if (auto former = declaration.request_capabilities.find("replay_endpoint_aliases");
            former != declaration.request_capabilities.end())
            for (auto it = former->begin(); it != former->end(); ++it)
                facts.aliases.emplace_back(it.key(), it->get<std::string>());
        replay_input.rows.push_back(std::move(facts));
    }
    auto replay_view = replay_catalogue::compile(std::move(replay_input));
    if (replay_view.code != replay_catalogue::Code::ok ||
        replay_view.selections.size() != inventory.rows.size())
        return endpoint_policy::refuse(HostEndpointPolicyCode::policy, {},
                                       "incomplete native replay catalogue");
    for (std::size_t i = 0; i < inventory.rows.size(); ++i) {
        auto const& record = inventory.rows[i];
        auto const& declaration = record.declaration;
        auto const& row = declaration.persisted;
        auto const& policy = record.policy.value;
        auto const& cold = *policy.cold;
        auto const& caps = declaration.request_capabilities;
        auto selected = std::move(replay_view.selections[i]);
        std::vector<replay::Binding> ordered;
        for (auto& binding : selected.bindings) {
            replay::Binding converted{std::move(binding.shape), std::move(binding.endpoint),
                                      std::move(binding.model)};
            ordered.push_back(std::move(converted));
        }
        auto aliases = std::move(selected.aliases);
        auto stamp = digest(record.configuration_digest, ordered, aliases);
        auto document = presentation_document(row.capabilities_blob);
        if (!stamp || !document)
            return endpoint_policy::refuse(HostEndpointPolicyCode::digest, row.endpoint_id,
                                           "native catalogue source stamp unavailable");
        auto cache = caps.value("prompt_cache", ir::Json::object());
        if (cache.is_null())
            cache = ir::Json::object();
        auto provider_key = row.provider;
        for (auto& ch : provider_key)
            if (ch >= 'A' && ch <= 'Z')
                ch = static_cast<char>(ch + ('a' - 'A'));
        catalogue_facts::Declaration data{
            row.endpoint_id,
            row.model_id,
            row.wire_shape,
            row.provider,
            std::move(provider_key),
            row.base_url,
            row.transport,
            row.display_name,
            decimal(row.context_window),
            decimal(row.max_output_tokens),
            static_cast<std::uint64_t>(row.context_window.value_or(0)),
            static_cast<std::uint64_t>(row.max_output_tokens.value_or(0)),
            row.supports_vision,
            row.supports_streaming,
            row.supports_tools,
            row.enabled,
            true,
            declaration.input_modalities,
            declaration.output_modalities,
            declaration.levels,
            declaration.default_level,
            std::to_string(row.priority),
            std::move(*document),
            std::move(cache)};
        auto compiled = catalogue_facts::compile(
            {true, std::move(data), std::move(*stamp), record.replay_origin, std::move(ordered),
             std::move(aliases), record.policy.effort_append, record.policy.effort_allowed,
             policy.route, cold, policy.mode});
        if (compiled.code != catalogue_facts::Code::ok || !compiled.facts)
            return endpoint_policy::refuse(HostEndpointPolicyCode::policy, row.endpoint_id,
                                           "native catalogue facts refused");
        auto facts = std::move(*compiled.facts);
        // Detached display facts only. Preserve the model image's decision even
        // for implicit and disabled modes, which both emit no explicit markers.
        if (facts.public_declaration && facts.public_declaration->presentation) {
            // Explicit decisions are only known when the shape opens a request.
            auto decision = policy.mode == "implicit"   ? "provider_automatic"
                            : policy.mode == "disabled" ? "disabled"
                                                        : "";
            (*facts.public_declaration->presentation)["prompt_cache_policy"] = {
                {"decision", decision}, {"dialect", policy.dialect}};
        }
        MountInput source{record.shape.path,
                          row.endpoint_id,
                          row.model_id,
                          cold.base_url,
                          row.wire_shape,
                          "pal:model:" + record.configuration_digest,
                          cold.mount_options.dump(),
                          record.ca,
                          {},
                          record.direct,
                          record.assembly.path,
                          record.strategy.path};
        facts.access = HostAccessSelection{record.assembly.path,
                                           {row.endpoint_id, row.model_id, cold.base_url,
                                            row.wire_shape, row.auth_kind, row.transport,
                                            row.credential_ref, cold.access_profile}};
        facts.mount.emplace(std::move(source));
        result.endpoints.push_back(std::move(facts));
    }
    return result;
}
}
