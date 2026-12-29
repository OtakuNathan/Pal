#pragma once
#if __has_include(<flux_foundry/memory/inplace_t.h>)
#include <flux_foundry/memory/inplace_t.h>
#else
#include <memory/inplace_t.h>
#endif
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_host_values.hpp"
#include "pal_native/json_values.hpp"
#include "request_policy.hpp"
#include "human_cache_observation.hpp"
#include "strategy/paid_terms.hpp"
#include <algorithm>
#include <limits>
#include <map>
#include <set>

namespace pal::native_v1::model {
// The same cold replay policy used by advice and measurement is the
// authority for the converter binding. No provider-specific strategy is
// inferred here. A conflicting authored policy is an explicit refusal.
inline bool bind_catalogue_replay(ir::Json* options, replay::Policy const* policy) {
    if (!options->is_object() || options->contains("verified_replay"))
        return false;
    if (!policy->edges.empty()) {
        auto grants = ir::Json::array();
        for (auto it = policy->edges.cbegin(); it != policy->edges.cend(); ++it) {
            if (it->source.shape != policy->target.shape ||
                it->source.endpoint == policy->target.endpoint)
                return false;
            grants.push_back(ir::Json::array({it->source.endpoint, it->source.model, it->origin,
                                              it->history, it->reasoning, it->compaction}));
        }
        wire_json::put(options, "verified_replay", transfer::move(grants));
    }
    std::set<replay::Binding> expected;
    std::set<std::string, std::less<>> aliases;
    for (auto binding = policy->accepted.cbegin(); binding != policy->accepted.cend(); ++binding) {
        if (binding->shape != policy->target.shape || *binding == policy->target)
            continue;
        expected.insert(*binding);
        if (binding->model == policy->target.model && policy->aliases.contains(binding->endpoint))
            aliases.insert(binding->endpoint);
    }
    if (auto existing = options->find("replay_bindings"); existing != options->end()) {
        if (!existing->is_array())
            return false;
        std::set<replay::Binding> authored;
        for (auto row = (*existing).cbegin(); row != (*existing).cend(); ++row) {
            if (!row->is_array() || row->size() != 3 || !(*row)[0].is_string() ||
                !(*row)[1].is_string() || !(*row)[2].is_string())
                return false;
            authored.insert({(*row)[0].get<std::string>(), (*row)[1].get<std::string>(),
                             (*row)[2].get<std::string>()});
        }
        if (authored != expected)
            return false;
    }
    if (auto existing = options->find("replay_aliases"); existing != options->end()) {
        if (!existing->is_array())
            return false;
        std::set<std::string, std::less<>> authored;
        for (auto item = (*existing).cbegin(); item != (*existing).cend(); ++item) {
            if (!item->is_string())
                return false;
            authored.insert(item->get<std::string>());
        }
        if (authored != aliases)
            return false;
    }
    if (expected.empty())
        options->erase("replay_bindings");
    else {
        auto rows = ir::Json::array();
        for (auto binding = expected.cbegin(); binding != expected.cend(); ++binding)
            rows.push_back(ir::Json::array({binding->shape, binding->endpoint, binding->model}));
        wire_json::put(options, "replay_bindings", transfer::move(rows));
    }
    if (aliases.empty())
        options->erase("replay_aliases");
    else
        wire_json::put(options, "replay_aliases", transfer::move(aliases));
    return true;
}

// Structural equality only: the selected image owns access semantics.
inline bool same_access_source(HostAccessSelection const* a,
                               HostAccessSelection const* b) noexcept {
    auto const* x = &a->input;
    auto const* y = &b->input;
    return a->image == b->image && x->endpoint == y->endpoint && x->model == y->model &&
           x->shape == y->shape && x->url == y->url && x->auth == y->auth &&
           x->transport == y->transport && x->credential_ref == y->credential_ref &&
           x->profile == y->profile;
}
class EndpointConfigurationService {
    std::uint64_t owner_, generation_ = 0;
    struct Inventory {
        std::map<std::string, HostEndpointFacts, std::less<>> entries;
        std::vector<std::string> order;
        std::optional<std::string> cache_snapshot{"{}"};
    };
    flux_foundry::inplace_t<Inventory> inventory_{Inventory{}};
    static std::optional<std::uint64_t> output_limit(HostEndpointFacts const* row) noexcept {
        if (row->generation_rules && row->generation_rules->output_limit)
            return row->generation_rules->output_limit;
        if (row->budget_rules && row->budget_rules->watermark)
            return row->budget_rules->watermark;
        return {};
    }
    static bool compatible(HostEndpointFacts const* before, HostEndpointFacts const* after) {
        if (before->replay_origin != after->replay_origin)
            return false;
        if (before->stub || after->stub) {
            if (before->portable_effort_updates != after->portable_effort_updates)
                return false;
        } else if (before->supports_effort_updates != after->supports_effort_updates ||
                   before->effort_append != after->effort_append)
            return false;
        return std::includes(after->declared_levels.begin(), after->declared_levels.end(),
                             before->declared_levels.begin(), before->declared_levels.end());
    }
    static bool append_public_presentation(HostEndpointFacts* row, ir::Json presentation,
                                           ir::Json* facts) {
        constexpr std::array<std::string_view, 17> fields{"context_window",
                                                          "max_output_tokens",
                                                          "max_output_tokens_upper_limit",
                                                          "supports_streaming",
                                                          "supports_tools",
                                                          "supports_vision",
                                                          "input_modalities",
                                                          "output_modalities",
                                                          "capabilities_wire",
                                                          "thinking_levels",
                                                          "default_thinking_level",
                                                          "direct_projection",
                                                          "display_name",
                                                          "provider",
                                                          "priority",
                                                          "enabled",
                                                          "transport"};
        ir::Json cache = nullptr;
        if (auto policy = presentation.find("prompt_cache_policy"); policy != presentation.end()) {
            if (!policy->is_object() || policy->size() != 2 || !(*policy)["decision"].is_string() ||
                !(*policy)["dialect"].is_string())
                return false;
            wire_json::replace(&cache, std::exchange(*policy, {}));
            presentation.erase(policy);
        }
        if (!presentation.is_object() || presentation.size() != fields.size())
            return false;
        for (auto field : fields)
            if (!presentation.contains(field))
                return false;
        for (auto field :
             {"context_window", "max_output_tokens", "max_output_tokens_upper_limit"}) {
            auto const* value = &presentation[field];
            // Public configured limits are not necessarily the native protocol
            // ceiling. Retain their exact decimal spelling, without narrowing.
            if (!value->is_null()) {
                if (!value->is_string())
                    return false;
                auto const* text = &value->get_ref<std::string const&>();
                if (text->empty() || text->front() < '1' || text->front() > '9' ||
                    !std::ranges::all_of(*text, [](char ch) { return ch >= '0' && ch <= '9'; }))
                    return false;
            }
        }
        for (auto field :
             {"supports_streaming", "supports_tools", "supports_vision", "direct_projection"})
            if (!presentation[field].is_boolean())
                return false;
        if (row->supports_vision && presentation["supports_vision"] != *row->supports_vision)
            return false;
        for (auto field : {"input_modalities", "output_modalities", "thinking_levels"}) {
            auto const* value = &presentation[field];
            if (!value->is_array() ||
                !std::ranges::all_of(*value, std::mem_fn(&ir::Json::is_string)))
                return false;
        }
        auto levels = presentation["thinking_levels"].get<std::vector<std::string>>();
        std::sort(levels.begin(), levels.end());
        if (levels != row->declared_levels)
            return false;
        auto const* level = &presentation["default_thinking_level"];
        if (!level->is_null() && !level->is_string())
            return false;
        if (row->generation_rules &&
            (level->is_null() ? std::string{} : level->get<std::string>()) !=
                row->generation_rules->default_level)
            return false;
        auto const* wire = &presentation["capabilities_wire"];
        if (!wire->is_string())
            return false;
        auto const* document = &wire->get_ref<std::string const&>();
        // The cold spec adapter supplies already validated open JSON. Keep its
        // exact numeric lexemes, including values beyond native numeric range.
        if (document->size() < 2 || document->front() != '{' || document->back() != '}' ||
            !ir::valid_utf8(*document))
            return false;
        // The catalogue list has a separate bounded public descriptor; it
        // intentionally contains no URL, authentication or opaque capabilities.
        if (!presentation["display_name"].is_null() && !presentation["display_name"].is_string())
            return false;
        if (!presentation["provider"].is_string() ||
            presentation["provider"].get_ref<std::string const&>().empty() ||
            (row->cache_declaration &&
             presentation["provider"] != row->cache_declaration->provider))
            return false;
        if (!presentation["enabled"].is_boolean() || !presentation["priority"].is_string() ||
            (presentation["transport"] != "http" && presentation["transport"] != "websocket"))
            return false;
        auto priority = std::string_view(presentation["priority"].get_ref<std::string const&>());
        if (priority.starts_with('-'))
            priority.remove_prefix(1);
        if (priority.empty() ||
            !std::ranges::all_of(priority, [](char ch) { return ch >= '0' && ch <= '9'; }))
            return false;
        auto summary = ir::Json{{"endpoint_id", (*facts)["endpoint_id"]},
                                {"model_id", (*facts)["model_id"]},
                                {"wire_shape", (*facts)["wire_shape"]}};
        for (auto field :
             {"context_window", "max_output_tokens", "supports_streaming", "supports_tools",
              "supports_vision", "thinking_levels", "default_thinking_level"})
            wire_json::put(&summary, field, presentation[field]);
        for (auto field : {"display_name", "provider", "priority", "enabled", "transport"}) {
            wire_json::put(&summary, field, std::exchange(presentation[field], {}));
            presentation.erase(field);
        }
        if (!cache.is_null())
            wire_json::put(&summary, "prompt_cache_policy", transfer::move(cache));
        if (ir::validate_wire_json(&summary))
            return false;
        row->public_summary.emplace(summary.dump());
        for (auto it = presentation.begin(); it != presentation.end(); ++it)
            wire_json::put(facts, it.key(), std::exchange(it.value(), {}));
        return true;
    }
    static bool freeze_public_metadata(HostEndpointFacts* row) {
        row->public_metadata.reset();
        row->public_summary.reset();
        if (!row->public_declaration)
            return true;
        if (!row->replay_policy)
            return false;
        auto const* declaration = &*row->public_declaration;
        auto const* policy = &*row->replay_policy;
        // Preserve the previous presentation order without deriving permission
        // from it. The admitted guard's exact set remains the authority.
        std::set<replay::Binding> displayed(declaration->ordered_bindings.begin(),
                                            declaration->ordered_bindings.end());
        if (displayed != policy->accepted ||
            displayed.size() != declaration->ordered_bindings.size())
            return false;
        auto bindings = ir::Json::array();
        for (auto binding = declaration->ordered_bindings.cbegin();
             binding != declaration->ordered_bindings.cend(); ++binding)
            bindings.push_back(
                ir::Json::array({binding->shape, binding->endpoint, binding->model}));
        auto const* flags = &declaration->instructions;
        auto facts = ir::Json{{"endpoint_id", row->endpoint},
                              {"model_id", policy->target.model},
                              {"wire_shape", policy->target.shape},
                              {"route_origin", row->replay_origin},
                              {"replay_compatible_bindings", transfer::move(bindings)},
                              {"supports_effort_updates", row->supports_effort_updates},
                              {"supports_request_instructions", (*flags)[0]},
                              {"supports_response_instructions", (*flags)[1]},
                              {"supports_suffix_instructions", (*flags)[2]},
                              {"supports_turn_scoped_instructions", (*flags)[3]},
                              {"supports_interaction_instructions", (*flags)[4]}};
        if (declaration->effort_relation) {
            auto relation = ir::Json::object();
            for (auto entry = row->effort_append.cbegin(); entry != row->effort_append.cend();
                 ++entry)
                wire_json::put(&relation, entry->first, entry->second);
            wire_json::put(&facts, "effort_append_from", transfer::move(relation));
        }
        if (declaration->presentation &&
            !append_public_presentation(row, *declaration->presentation, &facts))
            return false;
        if (ir::validate_wire_json(&facts))
            return false;
        row->public_metadata.emplace(facts.dump());
        return true;
    }
    static bool normalize(HostEndpointFacts* row) {
        if (row->endpoint.empty() || row->digest.empty() || row->replay_origin.empty())
            return false;
        if (row->cache_declaration &&
            (!row->replay_policy || row->cache_declaration->provider.empty() ||
             !row->cache_declaration->options.is_object() ||
             !ir::valid_utf8(row->cache_declaration->provider) ||
             !ir::valid_utf8(row->cache_declaration->base_url) || !ir::valid_utf8(row->endpoint) ||
             !ir::valid_utf8(row->replay_policy->target.model) ||
             !ir::valid_utf8(row->replay_policy->target.shape) ||
             ir::validate_wire_json(&row->cache_declaration->options)))
            return false;
        if (row->cache_declaration && row->cache_declaration->reminder) {
            auto const* value = &*row->cache_declaration->reminder;
            if ((value->mode != "disabled" && value->mode != "implicit" &&
                 value->mode != "explicit" && value->mode != "hybrid") ||
                (value->cache_turn_plan && value->mode != "explicit") ||
                (value->paid_carrier_capture && !value->cache_turn_plan) ||
                value->binding.size() != 64 || !std::ranges::all_of(value->binding, [](char c) {
                    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                }))
                return false;
        }
        if (row->generation_rules)
            row->generation_rules->declared.assign(row->declared_levels.begin(),
                                                   row->declared_levels.end());
        std::sort(row->declared_levels.begin(), row->declared_levels.end());
        row->declared_levels.erase(
            std::unique(row->declared_levels.begin(), row->declared_levels.end()),
            row->declared_levels.end());
        if (row->replay_policy) {
            auto const* policy = &*row->replay_policy;
            if (policy->target.endpoint != row->endpoint || policy->target.shape.empty() ||
                policy->target.model.empty() || policy->origin != row->replay_origin ||
                policy->catalog || policy->updates != row->supports_effort_updates ||
                policy->levels != std::set<std::string, std::less<>>(row->declared_levels.begin(),
                                                                     row->declared_levels.end()))
                return false;
        }
        // Relation dictionary key order is not semantically relevant. Per-target
        // source ordering retains the same exact descriptor semantics as Python.
        std::sort(row->effort_append.begin(), row->effort_append.end());
        if (std::ranges::adjacent_find(row->effort_append, {},
                                       &decltype(row->effort_append)::value_type::first) !=
            row->effort_append.end())
            return false;
        if (row->mount) {
            if (!row->mount->valid() || !row->replay_policy)
                return false;
            auto const* spec = &*row->mount->spec();
            auto const* target = &row->replay_policy->target;
            if (spec->endpoint_id != row->endpoint || spec->shape != target->shape ||
                spec->model_id != target->model || spec->scope.empty() || spec->base_url.empty() ||
                spec->image.empty() || spec->assembly_image.empty() || spec->strategy_image.empty())
                return false;
            auto parsed = ir::parse_json(spec->options);
            auto* options = std::get_if<ir::Json>(&parsed);
            if (!options || !bind_catalogue_replay(&*options, &*row->replay_policy))
                return false;
        }
        if (row->access) {
            if (!row->mount || !row->mount->valid())
                return false;
            auto const* mount = &*row->mount->spec();
            auto const* access = &*row->access;
            auto const* input = &access->input;
            if (access->image != mount->assembly_image || input->endpoint != mount->endpoint_id ||
                input->model != mount->model_id || input->url != mount->base_url ||
                input->shape != mount->shape || input->auth.empty() || input->transport.empty())
                return false;
        }
        return freeze_public_metadata(row);
    }

  public:
    [[nodiscard]] std::optional<settings::EffortRouteRules>
    effort_route(std::optional<std::string> endpoint) const {
        if (!endpoint)
            return {};
        auto it = inventory_.get().entries.find(*endpoint);
        if (it == inventory_.get().entries.end())
            return {};
        auto const* row = &it->second;
        if (!row->replay_policy || row->declared_levels.empty())
            return {};
        auto const* replay = &*row->replay_policy;
        std::vector<std::string> endpoints{*endpoint};
        for (auto alias = replay->aliases.cbegin(); alias != replay->aliases.cend(); ++alias)
            if (*alias != *endpoint &&
                replay->accepted.contains({replay->target.shape, *alias, replay->target.model}))
                endpoints.push_back(*alias);
        // An assembly describes the family vocabulary. The endpoint may
        // declare a strict subset, so only publish edges inside that subset.
        decltype(row->effort_append) edges;
        for (auto entry = row->effort_append.cbegin(); entry != row->effort_append.cend();
             ++entry) {
            if (!replay->levels.contains(entry->first))
                continue;
            auto* edge = &edges.emplace_back(entry->first, std::vector<std::string>{});
            for (auto base = entry->second.cbegin(); base != entry->second.cend(); ++base)
                if (replay->levels.contains(*base))
                    edge->second.push_back(*base);
        }
        return settings::EffortRouteRules{
            replay->target.model,        replay->target.shape, replay->origin,
            transfer::move(endpoints),   row->declared_levels, transfer::move(edges),
            row->supports_effort_updates};
    }
    explicit EndpointConfigurationService(std::uint64_t owner) noexcept : owner_(owner) {}
    struct Plan {
        HostCatalogReceipt receipt;
        std::map<std::string, HostEndpointFacts, std::less<>> entries{};
        std::vector<std::string> order{};
        std::optional<std::vector<std::string>> summaries{std::in_place};
        std::optional<std::string> cache_snapshot{};
    };
    [[nodiscard]] std::uint64_t generation() const noexcept {
        return generation_;
    }
    [[nodiscard]] std::optional<std::string>
    model_identity(std::optional<std::string> endpoint) const {
        if (!endpoint)
            return {};
        auto it = inventory_.get().entries.find(*endpoint);
        if (it == inventory_.get().entries.end() || !it->second.replay_policy)
            return {};
        return it->second.replay_policy->target.model;
    }
    [[nodiscard]] std::optional<usage::Identity>
    usage_identity(replay::CatalogBinding binding) const {
        if (binding.owner != owner_ ||
            !matches(binding.endpoint, binding.digest, binding.generation))
            return {};
        auto it = inventory_.get().entries.find(binding.endpoint);
        if (it == inventory_.get().entries.end() || !it->second.replay_policy)
            return {};
        auto const* row = &it->second;
        return usage::Identity{transfer::move(binding).endpoint, row->replay_policy->target.model,
                               row->cache_declaration ? row->cache_declaration->provider
                                                      : std::string{}};
    }
    [[nodiscard]] bool matches(std::string endpoint, std::string digest,
                               std::uint64_t generation) const noexcept {
        auto it = inventory_.get().entries.find(endpoint);
        return generation_ == generation && it != inventory_.get().entries.end() &&
               it->second.digest == digest;
    }
    [[nodiscard]] std::optional<settings::EffortQuery>
    effort_query(std::string endpoint, bool persist, std::string timestamp) const {
        auto found = inventory_.get().entries.find(endpoint);
        if (found == inventory_.get().entries.end() || !found->second.generation_rules)
            return {};
        auto const* rules = &*found->second.generation_rules;
        return settings::EffortQuery{
            transfer::move(endpoint), rules->declared, rules->allowed,
            rules->default_level,     persist,         transfer::move(timestamp)};
    }
    [[nodiscard]] std::optional<HostCatalogueEffortEntry>
    effort_entry(std::string endpoint, std::optional<std::string> effective) const {
        auto found = inventory_.get().entries.find(endpoint);
        if (found == inventory_.get().entries.end() || !found->second.replay_policy ||
            !found->second.generation_rules)
            return {};
        auto const* row = &found->second;
        return HostCatalogueEffortEntry{transfer::move(endpoint), row->replay_policy->target.model,
                                        row->generation_rules->declared, transfer::move(effective),
                                        row->supports_effort_updates};
    }
    [[nodiscard]] std::optional<settings::SelectionCapture>
    settings_capture(bool inventory, std::string timestamp) const {
        if (timestamp.empty())
            return {};
        settings::SelectionCapture result{inventory, {}};
        result.entries.reserve(inventory_.get().order.size());
        for (auto endpoint = inventory_.get().order.cbegin();
             endpoint != inventory_.get().order.cend(); ++endpoint) {
            auto const* row = &inventory_.get().entries.find(*endpoint)->second;
            if (!row->generation_rules)
                return {};
            auto const* rules = &*row->generation_rules;
            result.entries.push_back({*endpoint, rules->declared, rules->allowed,
                                      rules->default_level, true, timestamp});
        }
        return result;
    }
    [[nodiscard]] std::vector<std::string> selection_allowed(std::string endpoint) const {
        auto found = inventory_.get().entries.find(endpoint);
        if (found == inventory_.get().entries.end() || !found->second.generation_rules ||
            !found->second.generation_rules->allowed)
            return {};
        return *found->second.generation_rules->allowed;
    }
    [[nodiscard]] std::vector<std::string> selection_levels(std::string endpoint) const {
        auto found = inventory_.get().entries.find(endpoint);
        if (found == inventory_.get().entries.end())
            return {};
        auto const* row = &found->second;
        return row->generation_rules ? row->generation_rules->declared : row->declared_levels;
    }
    [[nodiscard]] bool selection_level(std::string endpoint, std::string level) const noexcept {
        auto found = inventory_.get().entries.find(endpoint);
        if (found == inventory_.get().entries.end())
            return false;
        auto const* row = &found->second;
        if (std::ranges::find(row->declared_levels, level) == row->declared_levels.end())
            return false;
        if (row->stub)
            return true;
        auto resolved = policy::resolve_effort_setting(
            {row->declared_levels,
             row->generation_rules ? row->generation_rules->allowed : std::nullopt, level,
             row->generation_rules ? row->generation_rules->default_level : std::string{}});
        return resolved.code == policy::EffortSettingCode::ok && resolved.effective &&
               *resolved.effective == level;
    }
    [[nodiscard]] bool matches(replay::CatalogBinding binding) const noexcept {
        return binding.owner == owner_ &&
               matches(std::exchange(binding.endpoint, {}), std::exchange(binding.digest, {}),
                       binding.generation);
    }
    [[nodiscard]] std::optional<HostCompactRoute>
    compact_route(replay::CatalogBinding binding) const noexcept {
        if (!matches(binding))
            return {};
        return inventory_.get().entries.find(binding.endpoint)->second.compact_route;
    }
    [[nodiscard]] std::optional<MountPin>
    bound_mount(replay::CatalogBinding binding) const noexcept {
        if (!matches(binding))
            return {};
        return inventory_.get().entries.find(binding.endpoint)->second.mount;
    }
    [[nodiscard]] std::optional<HostAccessSelection>
    bound_access(std::string endpoint, std::string digest, std::uint64_t generation) const {
        if (!matches(endpoint, transfer::move(digest), generation))
            return {};
        return inventory_.get().entries.find(endpoint)->second.access;
    }
    [[nodiscard]] std::optional<HostAccessSelection>
    bound_access(replay::CatalogBinding binding) const {
        if (binding.owner != owner_)
            return {};
        return bound_access(std::exchange(binding.endpoint, {}), std::exchange(binding.digest, {}),
                            binding.generation);
    }
    [[nodiscard]] HostCatalogueRouteReceipt select_route(HostCatalogueRouteQuery query,
                                                         std::optional<std::string> active) const {
        if (generation_ != query.generation)
            return {HostCatalogCode::stale};
        auto selected =
            query.preferred ? std::exchange(query.preferred, {}) : transfer::move(active);
        if (!selected || selected->empty())
            return {};
        auto it = inventory_.get().entries.find(*selected);
        if (it == inventory_.get().entries.end())
            return {};
        if (query.requires_vision) {
            if (!it->second.supports_vision)
                return {HostCatalogCode::invalid};
            if (!*it->second.supports_vision)
                return {};
        }
        return {HostCatalogCode::ok, transfer::move(selected)};
    }
    [[nodiscard]] HostCatalogueBindingReceipt
    catalogue_binding(HostCatalogueRouteQuery query, std::optional<std::string> active) const {
        auto route = select_route(transfer::move(query), transfer::move(active));
        if (route.code != HostCatalogCode::ok || !route.endpoint)
            return {route.code};
        auto const* row = &inventory_.get().entries.find(*route.endpoint)->second;
        if (!row->mount || !row->access)
            return {HostCatalogCode::invalid};
        return {HostCatalogCode::ok,
                replay::CatalogBinding{owner_, generation_, row->endpoint, row->digest},
                row->compact_route, row->supports_streaming};
    }
    [[nodiscard]] HostTextEndpointReceipt
    capture_text_endpoint(HostTextEndpointQuery query, std::optional<std::string> active) const {
        auto route = select_route({generation_, transfer::move(query).preferred, false},
                                  transfer::move(active));
        if (route.code != HostCatalogCode::ok)
            return {route.code};
        if (!route.endpoint)
            return {HostCatalogCode::invalid};
        auto const* row = &inventory_.get().entries.find(*route.endpoint)->second;
        if (row->stub || !row->mount || !row->access || !row->generation_rules ||
            !row->budget_rules || !row->public_metadata || !row->public_summary)
            return {HostCatalogCode::invalid};
        return {HostCatalogCode::ok,
                HostTextEndpoint{{owner_, generation_, row->endpoint, row->digest},
                                 *row->public_metadata}};
    }
    [[nodiscard]] HostCatalogueMetadataReceipt
    metadata_snapshot(HostCatalogueRouteQuery query, std::optional<std::string> active) const {
        if (query.requires_vision)
            return {HostCatalogCode::invalid};
        auto route = select_route(transfer::move(query), active);
        if (route.code != HostCatalogCode::ok)
            return {route.code};
        if (!route.endpoint)
            return {HostCatalogCode::ok, generation_, transfer::move(active), {}};
        auto const* row = &inventory_.get().entries.find(*route.endpoint)->second;
        if (!row->public_metadata)
            return {HostCatalogCode::invalid};
        return {HostCatalogCode::ok, generation_, transfer::move(active), row->public_metadata};
    }
    [[nodiscard]] std::optional<reminder::CaptureSource>
    reminder_source(replay::CatalogBinding binding) const {
        if (!matches(binding))
            return {};
        auto const* row = &inventory_.get().entries.find(binding.endpoint)->second;
        if (!row->cache_declaration || !row->cache_declaration->reminder ||
            row->cache_declaration->reminder->mode == "disabled" || !row->mount || !row->access ||
            !row->replay_policy)
            return {};
        auto const* value = &*row->cache_declaration;
        auto const* target = &row->replay_policy->target;
        CacheLifetimeQuery query{value->provider,         target->model,
                                 target->shape,           value->base_url,
                                 row->access->input.auth, row->access->input.transport};
        auto terms = declared_paid_terms(&value->options);
        if (!terms)
            return {};
        query.paid_terms.assign(std::make_move_iterator(terms->begin()),
                                std::make_move_iterator(terms->end()));
        if (auto ttl = value->options.find("reminder_ttl_seconds");
            ttl != value->options.end() && !ttl->is_null()) {
            if (!ttl->is_number_integer() ||
                (!ttl->is_number_unsigned() && ttl->get<std::int64_t>() <= 0) || *ttl == 0)
                return {};
            query.reminder_ttl.emplace(ttl->get<std::uint64_t>());
        }
        if (auto protocol = value->options.find("protocol"); protocol != value->options.end())
            query.general = *protocol == "general";
        return reminder::CaptureSource{transfer::move(binding), value->reminder->binding,
                                       transfer::move(query), value->reminder->paid_carrier_capture,
                                       value->reminder->cache_turn_plan};
    }
    // Select only the actual committed endpoint. No inventory materialization,
    // image load, provider call or mutating selection is performed.
    [[nodiscard]] std::variant<HostCatalogueReminderReceipt, std::string>
    reminder_target(HostCatalogueReminderQuery query, std::optional<std::string> active) const {
        using Reason = HostCatalogueReminderReason;
        auto route = select_route({query.generation, {}, false}, transfer::move(active));
        if (route.code != HostCatalogCode::ok)
            return HostCatalogueReminderReceipt{route.code, generation_};
        if (!route.endpoint)
            return HostCatalogueReminderReceipt{HostCatalogCode::ok, generation_,
                                                Reason::no_active_endpoint};
        auto const* row = &inventory_.get().entries.find(*route.endpoint)->second;
        if (!row->cache_declaration || !row->cache_declaration->reminder)
            return HostCatalogueReminderReceipt{HostCatalogCode::invalid, generation_};
        auto const* value = &*row->cache_declaration->reminder;
        if (value->mode == "disabled")
            return HostCatalogueReminderReceipt{HostCatalogCode::ok, generation_,
                                                Reason::cache_disabled};
        return value->binding;
    }
    [[nodiscard]] HostCatalogueCacheReceipt cache_snapshot(HostCatalogueViewQuery query) const {
        if (query.generation != generation_)
            return {HostCatalogCode::stale};
        if (!inventory_.get().cache_snapshot)
            return {HostCatalogCode::invalid};
        return {HostCatalogCode::ok, generation_, *inventory_.get().cache_snapshot};
    }
    [[nodiscard]] HostCatalogueViewReceipt catalogue_view(HostCatalogueViewQuery query,
                                                          std::optional<std::string> active) const {
        if (query.generation != generation_)
            return {HostCatalogCode::stale};
        HostCatalogueViewReceipt result{HostCatalogCode::ok, generation_, transfer::move(active)};
        if (result.selected && inventory_.get().entries.contains(*result.selected))
            result.effective.emplace(*result.selected);
        result.entries.reserve(inventory_.get().order.size());
        for (auto endpoint = inventory_.get().order.cbegin();
             endpoint != inventory_.get().order.cend(); ++endpoint) {
            auto found = inventory_.get().entries.find(*endpoint);
            if (found == inventory_.get().entries.end() || !found->second.replay_policy)
                return {HostCatalogCode::invalid};
            auto const* target = &found->second.replay_policy->target;
            result.entries.push_back(
                {*endpoint, target->model, target->shape, found->second.public_summary});
        }
        return result;
    }
    [[nodiscard]] HostCatalogueOutputReceipt
    output_budget(HostCatalogueOutputQuery query, std::optional<std::string> active) const {
        auto route = select_route({query.generation, std::exchange(query.preferred, {}), false},
                                  transfer::move(active));
        if (route.code != HostCatalogCode::ok)
            return {route.code};
        std::optional<std::uint64_t> limit;
        if (route.endpoint) {
            auto const* row = &inventory_.get().entries.find(*route.endpoint)->second;
            if (!row->generation_rules || !row->budget_rules)
                return {HostCatalogCode::invalid};
            if (auto bound = output_limit(row))
                limit.emplace(*bound);
        }
        auto budget = policy::output_budget(limit, query.requested, query.fallback);
        if (!budget)
            return {HostCatalogCode::invalid};
        return {HostCatalogCode::ok, limit, *budget};
    }
    [[nodiscard]] HostCatalogReplayReceipt replay_policy(HostCatalogReplayQuery query) const {
        if (!matches(query.endpoint, query.digest, query.generation))
            return {HostCatalogCode::stale};
        auto it = inventory_.get().entries.find(query.endpoint);
        if (!it->second.replay_policy ||
            (query.effort_updates && *query.effort_updates != it->second.replay_policy->updates))
            return {HostCatalogCode::invalid};
        auto policy = *it->second.replay_policy;
        policy.catalog.emplace(replay::CatalogBinding{owner_, generation_,
                                                      std::exchange(query.endpoint, {}),
                                                      std::exchange(query.digest, {})});
        return {HostCatalogCode::ok, replay::PolicyPin(transfer::move(policy))};
    }
    [[nodiscard]] std::optional<HostBudgetRules>
    budget_rules(replay::CatalogBinding binding) const noexcept {
        if (!matches(binding))
            return {};
        return inventory_.get().entries.find(binding.endpoint)->second.budget_rules;
    }
    [[nodiscard]] std::optional<HostRecoveryRules>
    recovery_rules(replay::CatalogBinding binding) const noexcept {
        if (!matches(binding))
            return {};
        return inventory_.get().entries.find(binding.endpoint)->second.recovery_rules;
    }
    template <class Resolve>
    [[nodiscard]] HostGenerationPolicyReceipt compile_policy(HostGenerationPolicyQuery query,
                                                             Resolve resolve) const {
        if (!matches(query.endpoint, query.digest, query.generation))
            return {HostCatalogCode::stale};
        auto const* row = &inventory_.get().entries.find(query.endpoint)->second;
        if (!row->generation_rules || !row->replay_policy)
            return {HostCatalogCode::invalid};
        // One owner turn checks the exact catalogue identity for both values.
        auto guard =
            replay_policy({query.endpoint, query.digest, query.generation, query.effort_updates});
        if (guard.code != HostCatalogCode::ok || !guard.pin)
            return {guard.code == HostCatalogCode::ok ? HostCatalogCode::invalid : guard.code};
        auto facts = *row->generation_rules;
        auto const* shape = &row->replay_policy->target.shape;
        std::uint8_t mask = 0;
        for (auto level = facts.declared.cbegin(); level != facts.declared.cend(); ++level) {
            auto index = policy::level_index(*level);
            if (!index || (facts.allowed &&
                           std::ranges::find(*facts.allowed, *level) == facts.allowed->end()))
                return {HostCatalogCode::invalid};
            mask |= static_cast<std::uint8_t>(1u << static_cast<unsigned>(*index));
        }
        auto request = std::exchange(query.request, {});
        // Resolve session defaults against the very same catalogue snapshot as
        // effort and replay. Explicit transform and isolated budgets stay bounded.
        if (request.output_source == policy::OutputSource::fallback) {
            auto output = policy::output_budget(output_limit(row), std::nullopt, request.output);
            if (!output)
                return {HostCatalogCode::invalid};
            request.output = *output;
        }
        policy::Input input{{mask, query.authorized_output_ceiling.value_or(facts.output_limit),
                             *shape == "anthropic_messages", *shape == "openai_response",
                             facts.default_context},
                            request.output,
                            request.level,
                            request.budget,
                            request.context,
                            request.selection,
                            request.configured};
        auto initial = policy::compile_retained(input);
        if (initial.decision.code != policy::Code::configured_level_required) {
            if (initial.decision.code != policy::Code::ok)
                guard.pin.reset();
            return {HostCatalogCode::ok, {}, transfer::move(initial), transfer::move(guard).pin};
        }
        auto setting = resolve(settings::EffortQuery{
            std::exchange(query.endpoint, {}), std::exchange(facts.declared, {}),
            std::exchange(facts.allowed, {}), std::exchange(facts.default_level, {}), query.persist,
            std::exchange(query.timestamp, {})});
        if (!setting.storage)
            return {HostCatalogCode::ok, transfer::move(setting).storage};
        if (!setting.declaration_valid)
            return {HostCatalogCode::invalid};
        auto resolved = policy::Input{
            input.rules,
            input.output,
            input.level,
            input.budget,
            input.context,
            input.selection,
            {policy::Configured::selected,
             setting.effective ? policy::level_index(*setting.effective) : std::nullopt}};
        auto result = policy::compile_retained(transfer::move(resolved));
        if (result.decision.code != policy::Code::ok)
            guard.pin.reset();
        return {HostCatalogCode::ok, transfer::move(setting).storage, transfer::move(result),
                transfer::move(guard).pin};
    }
    [[nodiscard]] Plan prepare(HostCatalogUpdate input) const {
        Plan candidate{{HostCatalogCode::ok, generation_, inventory_.get().entries.size(),
                        inventory_.get().entries.size()}};
        auto* receipt = &candidate.receipt;
        if (input.expected_generation != generation_) {
            receipt->code = HostCatalogCode::stale;
            return candidate;
        }
        bool require_bound_sources = input.require_bound_sources;
        if (input.compile_refusal) {
            receipt->code = input.compile_refusal->code == HostCatalogueCompileCode::digest
                                ? HostCatalogCode::compile_digest
                                : HostCatalogCode::compile;
            receipt->refused.assign(std::exchange(input.compile_refusal->endpoint, {}));
            return candidate;
        }
        if (generation_ == std::numeric_limits<std::uint64_t>::max()) {
            receipt->code = HostCatalogCode::invalid;
            return candidate;
        }
        for (auto value : transfer::Drain{transfer::move(input).endpoints}) {
            auto* row = &value;
            if ((require_bound_sources && (!row->mount || !row->access)) || !normalize(&*row) ||
                candidate.entries.contains(row->endpoint)) {
                receipt->code = HostCatalogCode::invalid;
                receipt->refused.assign(std::exchange(row->endpoint, {}));
                return candidate;
            }
            auto before = inventory_.get().entries.find(row->endpoint);
            if (before != inventory_.get().entries.end() && !compatible(&before->second, &*row)) {
                receipt->code = HostCatalogCode::replay_conflict;
                receipt->refused.assign(std::exchange(row->endpoint, {}));
                return candidate;
            }
            if (before == inventory_.get().entries.end())
                receipt->added.push_back(row->endpoint);
            auto key = row->endpoint;
            if (!row->public_summary)
                candidate.summaries.reset();
            else if (candidate.summaries)
                candidate.summaries->push_back(*row->public_summary);
            candidate.order.push_back(key);
            candidate.entries.emplace(transfer::move(key), transfer::move(value));
        }
        // Compile once with the candidate generation. Older explicit catalogue
        // fixtures lacking the cold declaration cannot author a cache snapshot.
        auto cache = ir::Json::object();
        bool complete = true;
        for (auto name = candidate.order.cbegin(); name != candidate.order.cend(); ++name) {
            auto const* endpoint = &*name;
            auto const* row = &candidate.entries.find(*endpoint)->second;
            if (!row->cache_declaration) {
                complete = false;
                break;
            }
            auto const* declaration = &*row->cache_declaration;
            auto options = declaration->options;
            auto origin = options.empty() ? "default" : "endpoint";
            wire_json::put(&options, "origin", origin);
            wire_json::put(&options, "generation", std::to_string(generation_ + 1));
            wire_json::put(&cache, *endpoint,
                           {{"model_id", row->replay_policy->target.model},
                            {"provider", declaration->provider},
                            {"wire_shape", row->replay_policy->target.shape},
                            {"base_url", declaration->base_url},
                            {"policy", transfer::move(options)}});
        }
        if (complete)
            candidate.cache_snapshot.emplace(cache.dump());
        for (auto entry = inventory_.get().entries.cbegin();
             entry != inventory_.get().entries.cend(); ++entry)
            if (!candidate.entries.contains(entry->first))
                receipt->removed.push_back(entry->first);
        std::sort(receipt->added.begin(), receipt->added.end());
        return candidate;
    }
    [[nodiscard]] HostCatalogReceipt commit(Plan plan) {
        if (plan.receipt.code != HostCatalogCode::ok || plan.receipt.generation != generation_) {
            plan.receipt.code = HostCatalogCode::stale;
            return transfer::move(plan).receipt;
        }
        // Readers observe one generation of routes, presentation order and cache policy.
        inventory_.emplace(Inventory{std::exchange(plan.entries, {}), std::exchange(plan.order, {}),
                                     std::exchange(plan.cache_snapshot, {})});
        plan.receipt.generation = ++generation_;
        plan.receipt.count = inventory_.get().entries.size();
        if (plan.summaries)
            plan.receipt.public_summaries.emplace(*std::exchange(plan.summaries, {}));
        else
            plan.receipt.public_summaries.reset();
        return transfer::move(plan).receipt;
    }
};
}
