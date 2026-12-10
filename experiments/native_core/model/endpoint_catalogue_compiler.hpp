#pragma once
#include "endpoint_policy_inventory.hpp"
#include "replay_catalogue.hpp"
#include <set>

namespace pal::native_v1::model {
namespace endpoint_catalogue {
inline ir::Json decimal(std::optional<std::int64_t> value) { return value ? ir::Json(std::to_string(*value)) : ir::Json(nullptr); }
inline ir::Json upper_decimal(std::uint64_t value) { return value ? ir::Json(std::to_string(value)) : ir::Json(nullptr); }
inline std::optional<std::string> presentation_document(std::string source) {
  source = endpoints::declarations::strip(std::move(source));
  if(source.starts_with("\xef\xbb\xbf")) source = endpoints::declarations::strip(source.substr(3));
  if(source == "null") return "{}";
  if(source.size() < 2 || source.front() != '{' || source.back() != '}') return {};
  return source;
}
inline std::optional<std::string> digest(std::string policy, std::vector<replay::Binding> const& bindings, std::set<std::string, std::less<>> const& aliases) {
  auto ordered = ir::Json::array();
  for(auto const& row : bindings) ordered.push_back(ir::Json::array({row.shape, row.endpoint, row.model}));
  return endpoint_policy::sha256(ir::Json::array({"pal.native.catalogue.binding.v1", std::move(policy), std::move(ordered), aliases}).dump(-1, ' ', true));
}
}
inline std::variant<HostCatalogUpdate, HostEndpointPolicyInventory> compile_bound_catalogue(HostEndpointPolicyInventory inventory, std::uint64_t expected) {
  using namespace endpoint_catalogue;
  if(!inventory) return inventory;
  HostCatalogUpdate result{expected, {}, true};
  result.endpoints.reserve(inventory.rows.size());
  replay_catalogue::Input replay_input;
  replay_input.rows.reserve(inventory.rows.size());
  for(auto const& record : inventory.rows) {
    auto const& declaration = record.declaration;
    auto const& row = declaration.persisted;
    if(!record.policy.value.cold) return endpoint_policy::refuse(HostEndpointPolicyCode::policy, row.endpoint_id, "incomplete native policy inventory");
    auto const& cold = *record.policy.value.cold;
    replay_catalogue::Row facts{row.endpoint_id,
                                row.model_id,
                                row.wire_shape,
                                record.replay_origin,
                                record.assembly.identity,
                                cold.base_url,
                                row.auth_kind,
                                row.credential_ref,
                                cold.access_profile,
                                cold.replay_family,
                                declaration.image ? std::optional<std::string>(declaration.image->replay_contract) : std::nullopt};
    if(auto former = declaration.request_capabilities.find("replay_endpoint_aliases"); former != declaration.request_capabilities.end())
      for(auto it = former->begin(); it != former->end(); ++it) facts.aliases.emplace_back(it.key(), it->get<std::string>());
    replay_input.rows.push_back(std::move(facts));
  }
  auto replay_view = replay_catalogue::compile(std::move(replay_input));
  if(replay_view.code != replay_catalogue::Code::ok || replay_view.selections.size() != inventory.rows.size())
    return endpoint_policy::refuse(HostEndpointPolicyCode::policy, {}, "incomplete native replay catalogue");
  for(std::size_t i = 0; i < inventory.rows.size(); ++i) {
    auto const& record = inventory.rows[i];
    auto const& declaration = record.declaration;
    auto const& row = declaration.persisted;
    auto const& policy = record.policy.value;
    auto const& cold = *policy.cold;
    auto const& route = policy.route;
    auto const& caps = declaration.request_capabilities;
    auto selected = std::move(replay_view.selections[i]);
    std::vector<replay::Binding> ordered;
    std::set<replay::Binding> accepted;
    for(auto& binding : selected.bindings) {
      replay::Binding converted{std::move(binding.shape), std::move(binding.endpoint), std::move(binding.model)};
      accepted.insert(converted);
      ordered.push_back(std::move(converted));
    }
    auto aliases = std::move(selected.aliases);
    auto stamp = digest(record.configuration_digest, ordered, aliases);
    auto document = presentation_document(row.capabilities_blob);
    if(!stamp || !document) return endpoint_policy::refuse(HostEndpointPolicyCode::digest, row.endpoint_id, "native catalogue source stamp unavailable");
    bool updates = !record.policy.effort_append.empty();
    HostEndpointFacts facts{row.endpoint_id, *stamp, record.replay_origin};
    facts.supports_effort_updates = updates;
    facts.portable_effort_updates = updates;
    facts.effort_append = record.policy.effort_append;
    facts.declared_levels = declaration.levels;
    facts.replay_policy = replay::Policy{{row.wire_shape, row.endpoint_id, row.model_id},
                                         record.replay_origin,
                                         std::move(accepted),
                                         std::move(aliases),
                                         {declaration.levels.begin(), declaration.levels.end()},
                                         updates,
                                         {},
                                         cold.history};
    auto output = static_cast<std::uint64_t>(row.max_output_tokens.value_or(0));
    facts.generation_rules = HostGenerationRules{output, cold.reasoning_context, record.policy.effort_allowed, declaration.default_level};
    facts.budget_rules = HostBudgetRules{route.physical_window, route.max_input, route.standard_input,
                                         static_cast<std::uint64_t>(row.context_window.value_or(0)), !route.counter.empty()};
    if(route.compact != "semantic_checkpoint" && route.compact != "openai_responses")
      return endpoint_policy::refuse(HostEndpointPolicyCode::policy, row.endpoint_id, "unsupported selected compact route");
    auto target = route.physical_window;
    for(auto bound : {route.max_input, route.standard_input, static_cast<std::uint64_t>(row.context_window.value_or(0))})
      if(bound) target = target ? std::min(target, bound) : bound;
    facts.compact_route = HostCompactRoute{route.compact == "semantic_checkpoint" ? HostCompactMode::semantic_checkpoint : HostCompactMode::opaque_window,
                                           target ? std::max<std::uint64_t>(1, std::min<std::uint64_t>(20000, target / 2)) : 20000};
    facts.supports_vision = row.supports_vision;
    facts.supports_streaming = row.supports_streaming;
    facts.recovery_rules = HostRecoveryRules{cold.recovery_enabled, std::min(output, ::pal::native_v1::model::policy::maximum_output_tokens),
                                             std::min(cold.recovery_upper, ::pal::native_v1::model::policy::maximum_output_tokens), cold.recovery_attempts};
    auto cache = caps.value("prompt_cache", ir::Json::object());
    if(cache.is_null()) cache = ir::Json::object();
    auto provider_key = row.provider;
    for(auto& ch : provider_key)
      if(ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    auto reminder_binding =
        endpoint_policy::sha256(ir::Json::array({row.endpoint_id, row.model_id, std::move(provider_key), row.wire_shape, row.base_url}).dump());
    if(!reminder_binding) return endpoint_policy::refuse(HostEndpointPolicyCode::digest, row.endpoint_id, "native reminder binding unavailable");
    facts.cache_declaration = HostCacheDeclaration{
        row.provider, row.base_url, std::move(cache),
        HostCacheReminderDeclaration{record.policy.value.mode, std::move(*reminder_binding), cold.paid_carrier_capture, cold.cache_turn_plan}};
    auto presentation = ir::Json{{"context_window", decimal(row.context_window)},
                                 {"max_output_tokens", decimal(row.max_output_tokens)},
                                 {"max_output_tokens_upper_limit", upper_decimal(cold.recovery_upper)},
                                 {"supports_streaming", row.supports_streaming},
                                 {"supports_tools", row.supports_tools},
                                 {"supports_vision", row.supports_vision},
                                 {"input_modalities", declaration.input_modalities},
                                 {"output_modalities", declaration.output_modalities},
                                 {"capabilities_wire", std::move(*document)},
                                 {"thinking_levels", declaration.levels},
                                 {"default_thinking_level", declaration.default_level},
                                 {"direct_projection", true},
                                 {"display_name", row.display_name ? ir::Json(*row.display_name) : ir::Json(nullptr)},
                                 {"provider", row.provider},
                                 {"priority", std::to_string(row.priority)},
                                 {"enabled", row.enabled},
                                 {"transport", row.transport}};
    facts.public_declaration = HostPublicMetadataDeclaration{cold.instructions, true, std::move(ordered), std::move(presentation)};
    MountInput source{record.shape.path,         row.endpoint_id, row.model_id, cold.base_url, row.wire_shape,       "pal:model:" + record.configuration_digest,
                      cold.mount_options.dump(), record.ca,       {},           record.direct, record.assembly.path, record.strategy.path};
    facts.access = HostAccessSelection{
        record.assembly.path,
        {row.endpoint_id, row.model_id, cold.base_url, row.wire_shape, row.auth_kind, row.transport, row.credential_ref, cold.access_profile}};
    facts.mount.emplace(std::move(source));
    result.endpoints.push_back(std::move(facts));
  }
  return result;
}
}
