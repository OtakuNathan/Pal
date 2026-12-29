#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_host_values.hpp"
#include "pal_native/utf8_validate.hpp"
#include "request_policy.hpp"
#include "canonical_json_digest.hpp"
#include <algorithm>

namespace pal::native_v1::model::catalogue_facts {
inline constexpr unsigned contract_version = 2;
struct Declaration {
    std::string endpoint, model, shape, provider, provider_lower, url, transport;
    std::optional<std::string> display_name, context_decimal, output_decimal;
    std::uint64_t context = 0, output = 0;
    bool vision = false, streaming = false, tools = false, enabled = true, direct = true;
    std::vector<std::string> input_modalities, output_modalities, levels;
    std::string default_level, priority, capabilities_document;
    ir::Json cache_options = ir::Json::object();
};
struct Input {
    bool valid = true;
    Declaration declaration;
    std::string digest, origin;
    std::vector<replay::Binding> ordered;
    std::set<std::string, std::less<>> aliases;
    std::vector<std::pair<std::string, std::vector<std::string>>> effort_append;
    std::optional<std::vector<std::string>> effort_allowed;
    BindingRoutePolicy route;
    BindingColdPolicy cold;
    std::string cache_mode;
};
enum class Code { ok, invalid, digest };
struct Receipt {
    Code code = Code::invalid;
    std::optional<HostEndpointFacts> facts{};
};
inline ir::Json optional_text(std::optional<std::string> value) {
    return value ? ir::Json(*transfer::move(value)) : ir::Json(nullptr);
}
inline std::optional<std::string> reminder(Declaration const* d) {
    canonical_json_digest::Writer writer;
    if (!writer.append("["))
        return {};
    std::array<std::string_view, 5> fields{d->endpoint, d->model, d->provider_lower, d->shape,
                                           d->url};
    for (std::size_t i = 0; i < fields.size(); ++i)
        if ((i && !writer.append(",")) || !ir::valid_utf8(fields[i]) || !writer.string(fields[i]))
            return {};
    if (!writer.append("]"))
        return {};
    auto digest = writer.finish();
    if (digest.code != canonical_json_digest::Code::ok)
        return {};
    return transfer::move(digest).digest;
}
inline Receipt compile(Input input) {
    auto* d = &input.declaration;
    auto* route = &input.route;
    auto* cold = &input.cold;
    if (!input.valid || d->endpoint.empty() || d->model.empty() || d->shape.empty() ||
        input.origin.empty() || input.digest.empty() || d->capabilities_document.size() < 2 ||
        d->capabilities_document.front() != '{' || d->capabilities_document.back() != '}' ||
        !d->cache_options.is_object() || (!route->counter.empty() && route->counter != d->shape) ||
        route->compact.empty())
        return {};
    replay::Binding target{d->shape, d->endpoint, d->model};
    std::set<replay::Binding> accepted(input.ordered.begin(), input.ordered.end());
    if (accepted.size() != input.ordered.size() || !accepted.contains(target))
        return {};
    auto binding = reminder(d);
    if (!binding)
        return {Code::digest};
    auto updates = !input.effort_append.empty();
    HostEndpointFacts facts{d->endpoint,
                            std::exchange(input.digest, {}),
                            std::exchange(input.origin, {}),
                            false,
                            updates,
                            updates,
                            std::exchange(input.effort_append, {}),
                            d->levels};
    facts.replay_policy.emplace(replay::Policy{transfer::move(target),
                                               facts.replay_origin,
                                               transfer::move(accepted),
                                               std::exchange(input.aliases, {}),
                                               {d->levels.begin(), d->levels.end()},
                                               updates,
                                               {},
                                               cold->history});
    facts.generation_rules.emplace(HostGenerationRules{d->output, cold->reasoning_context,
                                                       std::exchange(input.effort_allowed, {}),
                                                       d->default_level});
    facts.budget_rules.emplace(HostBudgetRules{route->physical_window, route->max_input,
                                               route->standard_input, d->context,
                                               !route->counter.empty()});
    auto compact_target = route->physical_window;
    for (auto bound : {route->max_input, route->standard_input, d->context})
        if (bound)
            compact_target = compact_target ? std::min(compact_target, bound) : bound;
    facts.compact_route.emplace(HostCompactRoute{
        route->compact == "semantic_checkpoint" ? HostCompactMode::semantic_checkpoint
                                                : HostCompactMode::opaque_window,
        compact_target
            ? std::max<std::uint64_t>(1, std::min<std::uint64_t>(20000, compact_target / 2))
            : 20000,
        route->compact_with_tools});
    facts.supports_vision.emplace(d->vision);
    facts.supports_streaming = d->streaming;
    facts.recovery_rules.emplace(HostRecoveryRules{
        cold->recovery_enabled, std::min(d->output, policy::maximum_output_tokens),
        std::min(cold->recovery_upper, policy::maximum_output_tokens), cold->recovery_attempts});
    facts.cache_declaration.emplace(HostCacheDeclaration{
        d->provider, d->url, std::exchange(d->cache_options, {}),
        HostCacheReminderDeclaration{std::exchange(input.cache_mode, {}), *transfer::move(binding),
                                     cold->paid_carrier_capture, cold->cache_turn_plan}});
    ir::Json presentation{
        {"context_window", optional_text(std::exchange(d->context_decimal, {}))},
        {"max_output_tokens", optional_text(std::exchange(d->output_decimal, {}))},
        {"max_output_tokens_upper_limit",
         cold->recovery_upper ? ir::Json(std::to_string(cold->recovery_upper)) : ir::Json(nullptr)},
        {"supports_streaming", d->streaming},
        {"supports_tools", d->tools},
        {"supports_vision", d->vision},
        {"input_modalities", std::exchange(d->input_modalities, {})},
        {"output_modalities", std::exchange(d->output_modalities, {})},
        {"capabilities_wire", std::exchange(d->capabilities_document, {})},
        {"thinking_levels", std::exchange(d->levels, {})},
        {"default_thinking_level", std::exchange(d->default_level, {})},
        {"direct_projection", d->direct},
        {"display_name", optional_text(std::exchange(d->display_name, {}))},
        {"provider", std::exchange(d->provider, {})},
        {"priority", std::exchange(d->priority, {})},
        {"enabled", d->enabled},
        {"transport", std::exchange(d->transport, {})}};
    facts.public_declaration.emplace(HostPublicMetadataDeclaration{
        cold->instructions, true, std::exchange(input.ordered, {}), transfer::move(presentation)});
    return {Code::ok, transfer::move(facts)};
}
}
