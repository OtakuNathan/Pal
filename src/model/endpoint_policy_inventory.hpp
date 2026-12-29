#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_host_values.hpp"
#include "endpoint_declaration.hpp"
#include "route_origin.hpp"
#include "pal_native/utf8_validate.hpp"
#include "pal_native/json_values.hpp"
#include <openssl/evp.h>
#include <array>
#include <cstdlib>
#include <map>

namespace pal::native_v1::model {
namespace endpoint_policy {
inline std::optional<std::string> sha256(std::string_view bytes) noexcept {
    std::array<unsigned char, 32> result{};
    unsigned size = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), result.data(), &size, EVP_sha256(), nullptr) != 1 ||
        size != result.size())
        return {};
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (auto byte : result) {
        out.push_back(hex[byte >> 4]);
        out.push_back(hex[byte & 15]);
    }
    return out;
}
// A role always connects to its local entry. The issuer can also pass the
// public policy origin needed by the strategy and assembly images. It can
// never override the transport URL or affect an ordinary resident endpoint.
inline std::optional<std::string_view>
policy_url(endpoints::Declaration const* declaration) noexcept {
    auto const* row = &declaration->persisted;
    if (row->base_url != "http://pal-model-entry" || row->credential_ref != "PAL_ROLE_MODEL_TOKEN")
        return row->base_url;
    auto const* raw = std::getenv("PAL_NATIVE_MODEL_POLICY_ORIGIN");
    if (!raw || !*raw)
        return row->base_url;
    auto const* socket = std::getenv("PAL_NATIVE_MODEL_ENTRY_SOCKET");
    std::string_view origin(raw);
    if (!socket || !*socket || row->transport != "http" || row->auth_kind != "api_key_ref" ||
        !origin.starts_with("https://") || origin.size() <= 8 || origin.size() > 256 ||
        origin[8] == '/' ||
        origin.substr(8).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-/") !=
            std::string_view::npos)
        return {};
    return origin;
}
// Preserve existing durable replay identity bytes, including Python's
// default ASCII escaping and comma-space list separators. No new provider
// compatibility rule is inferred from this digest.
inline std::optional<std::string> replay_origin(endpoints::Declaration const* value,
                                                std::string_view policy_base) {
    auto const* row = &value->persisted;
    auto profile = value->request_capabilities.find("access_profile");
    if (profile != value->request_capabilities.end() && !profile->is_string() &&
        !profile->is_null())
        return {};
    route_origin::Input input;
    input.fields.reserve(value->image ? 7 : 6);
    auto append = [fields = &input.fields](std::string_view bytes) {
        auto decoded = utf8::points(bytes);
        if (!decoded)
            return false;
        fields->push_back(*transfer::move(decoded));
        return true;
    };
    if (!append(row->model_id) || !append(row->wire_shape) || !append(policy_base) ||
        !append(row->auth_kind) || !append(row->credential_ref))
        return {};
    if (profile != value->request_capabilities.end() && profile->is_null())
        input.fields.emplace_back();
    else if (!append(profile == value->request_capabilities.end() ? std::string{}
                                                                  : profile->get<std::string>()))
        return {};
    if (value->image && !append(value->image->replay_contract))
        return {};
    auto receipt = route_origin::compile(transfer::move(input));
    if (receipt.code != canonical_json_digest::Code::ok)
        return {};
    return transfer::move(receipt).digest;
}
inline ir::Json artifact(ColdImageArtifact const* value) {
    return ir::Json::array({value->identity, value->path, value->revision});
}
inline std::optional<std::string> declaration_digest(endpoints::Row const* row) {
    auto raw = ir::Json::object();
#define PAL_ENDPOINT_TEXT(field) wire_json::put(&raw, #field, row->field);
#define PAL_ENDPOINT_OPTIONAL_TEXT(field)                                                          \
    wire_json::put(&raw, #field, row->field ? ir::Json(*row->field) : ir::Json(nullptr));
#define PAL_ENDPOINT_OPTIONAL_INT(field)                                                           \
    wire_json::put(&raw, #field, row->field ? ir::Json(*row->field) : ir::Json(nullptr));
#define PAL_ENDPOINT_INT(field) wire_json::put(&raw, #field, row->field);
#define PAL_ENDPOINT_BOOL(field) wire_json::put(&raw, #field, row->field);
#define PAL_ENDPOINT_JSON(field) PAL_ENDPOINT_TEXT(field)
#include "pal_native/endpoint_catalog_fields.def"
#undef PAL_ENDPOINT_TEXT
#undef PAL_ENDPOINT_OPTIONAL_TEXT
#undef PAL_ENDPOINT_OPTIONAL_INT
#undef PAL_ENDPOINT_INT
#undef PAL_ENDPOINT_BOOL
#undef PAL_ENDPOINT_JSON
    if (ir::validate_wire_json(&raw))
        return {};
    return sha256(raw.dump(-1, ' ', true));
}
inline std::optional<std::string> configuration_digest(HostEndpointPolicyRecord const* value,
                                                       std::uint64_t minimum,
                                                       std::uint64_t threshold) {
    auto const* declaration = &value->declaration;
    auto const* row = &declaration->persisted;
    auto configuration = ir::Json::array(
        {row->endpoint_id, row->provider, row->model_id, row->wire_shape, row->transport,
         row->base_url, row->auth_kind, row->credential_ref, row->context_window.value_or(0),
         row->max_output_tokens.value_or(0), row->supports_tools, row->supports_streaming,
         row->supports_vision, declaration->levels, declaration->default_level,
         declaration->input_modalities, declaration->output_modalities,
         declaration->request_capabilities});
    auto const* reply = &value->policy;
    auto const* policy = &reply->value;
    auto marker = policy->marker ? ir::Json::array({policy->marker->gateway, policy->marker->limit})
                                 : ir::Json(nullptr);
    auto economic = policy->economic
                        ? ir::Json::array({policy->economic->gateway, policy->economic->minimum,
                                           policy->economic->threshold, policy->economic->read,
                                           policy->economic->anchor, policy->economic->frontier,
                                           policy->economic->generation})
                        : ir::Json(nullptr);
    auto const* route = &policy->route;
    if (!policy->cold)
        return {};
    auto const* cold = &*policy->cold;
    auto const* h = &cold->history;
    auto compiled = ir::Json::array(
        {cold->base_url, cold->access_profile, cold->replay_family, cold->mount_options,
         ir::Json::array({h->vision, h->scoped, h->effort, h->unbound_reasoning,
                          h->private_recovery, h->root_instructions, h->manual_budget,
                          h->reasoning_context}),
         cold->instructions,
         cold->reasoning_context ? ir::Json(static_cast<unsigned>(*cold->reasoning_context))
                                 : ir::Json(nullptr),
         cold->recovery_enabled, cold->recovery_upper, cold->recovery_attempts,
         cold->paid_carrier_capture, cold->cache_turn_plan, value->ca, value->direct});
    auto allowed = reply->effort_allowed ? ir::Json(*reply->effort_allowed) : ir::Json(nullptr);
    // Semantic policy stamp, separate from the exact raw declaration stamp.
    // Discovery and display changes do not mutate model binding identity.
    // The full catalogue will additionally bind cross-endpoint replay facts.
    auto material = ir::Json::array(
        {"pal.native.endpoint.policy.v1", transfer::move(configuration), artifact(&value->shape),
         artifact(&value->assembly), artifact(&value->strategy), minimum, threshold,
         value->replay_origin,
         ir::Json::array({policy->mode, policy->dialect, policy->profile_id, policy->strategy,
                          policy->affinity, policy->affinity_profile, transfer::move(marker),
                          transfer::move(economic), policy->wire_options,
                          ir::Json::array({route->counter, route->compact, route->physical_window,
                                           route->max_input, route->standard_input}),
                          transfer::move(allowed), reply->effort_append,
                          transfer::move(compiled)})});
    if (ir::validate_wire_json(&material))
        return {};
    return sha256(nlohmann::json(material).dump(-1, ' ', true));
}
inline HostEndpointPolicyInventory refuse(HostEndpointPolicyCode code, std::string endpoint,
                                          std::string diagnostic, RegistryStatus image_status) {
    return {.code = code,
            .image_status = image_status,
            .refused = transfer::move(endpoint),
            .diagnostic = transfer::move(diagnostic),
            .rows = {}};
}
inline HostEndpointPolicyInventory refuse(HostEndpointPolicyCode code, std::string endpoint,
                                          std::string diagnostic) {
    return refuse(code, transfer::move(endpoint), transfer::move(diagnostic), {});
}

using Artifacts = std::map<std::string, ColdImageArtifact, std::less<>>;
inline std::optional<Artifacts> registry(std::vector<ColdImageArtifact> input) {
    Artifacts out;
    for (auto item : transfer::Drain{transfer::move(input)}) {
        if (!endpoints::declarations::image_name(item.identity) ||
            !endpoints::declarations::exact_nonempty(item.path) ||
            !endpoints::declarations::exact_nonempty(item.revision))
            return {};
        auto key = item.identity;
        if (!out.emplace(transfer::move(key), transfer::move(item)).second)
            return {};
    }
    return out;
}
}
template <class Describe, class Resolve>
HostEndpointPolicyInventory compile_endpoint_policies(endpoints::DeclarationInventory declarations,
                                                      HostEndpointPolicyQuery query,
                                                      bool secrets_available, Describe describe,
                                                      Resolve resolve) {
    using namespace endpoint_policy;
    if (!declarations) {
        auto result = refuse(declarations.field == endpoints::DeclarationField::none
                                 ? HostEndpointPolicyCode::storage
                                 : HostEndpointPolicyCode::declaration,
                             std::exchange(declarations.refused, {}),
                             std::exchange(declarations.diagnostic, {}));
        result.storage = declarations.code;
        result.sqlite_code = declarations.sqlite_code;
        result.field = declarations.field;
        return result;
    }
    auto shapes = registry(std::exchange(query.shapes, {})),
         assemblies = registry(std::exchange(query.assemblies, {})),
         strategies = registry(std::exchange(query.strategies, {}));
    if (!shapes || !assemblies || !strategies)
        return refuse(HostEndpointPolicyCode::deployment, "",
                      "invalid native deployment image registry");
    if (query.declared_transport &&
        (!query.selections.empty() ||
         (!query.declared_transport->ca.empty() &&
          !endpoints::declarations::exact_nonempty(query.declared_transport->ca))))
        return refuse(HostEndpointPolicyCode::deployment, "",
                      "invalid declaration-authoritative transport policy");
    std::map<std::string, ColdEndpointSelection, std::less<>> selections;
    for (auto selected : transfer::Drain{std::exchange(query.selections, {})}) {
        auto key = selected.endpoint;
        if (!endpoints::declarations::exact_nonempty(key) ||
            !assemblies->contains(selected.assembly) || !strategies->contains(selected.strategy) ||
            (!selected.ca.empty() && !endpoints::declarations::exact_nonempty(selected.ca)) ||
            !selections.emplace(transfer::move(key), transfer::move(selected)).second)
            return refuse(HostEndpointPolicyCode::deployment, "",
                          "invalid native deployment endpoint selection");
    }
    HostEndpointPolicyInventory result;
    result.rows.reserve(declarations.rows.size());
    for (auto declaration : transfer::Drain{std::exchange(declarations.rows, {})}) {
        auto const* row = &declaration.persisted;
        auto shape = shapes->find(row->wire_shape);
        if (shape == shapes->end())
            return refuse(HostEndpointPolicyCode::missing_image, row->endpoint_id,
                          "native endpoint shape registration missing");
        std::optional<ColdEndpointSelection> selection;
        if (query.declared_transport) {
            if (!declaration.image)
                return refuse(HostEndpointPolicyCode::missing_image, row->endpoint_id,
                              "native endpoint image declaration required");
            selection.emplace(ColdEndpointSelection{
                row->endpoint_id, declaration.image->assembly, declaration.image->common_strategy,
                query.declared_transport->ca, query.declared_transport->direct});
        } else {
            auto selected = selections.find(row->endpoint_id);
            if (selected == selections.end())
                return refuse(HostEndpointPolicyCode::missing_image, row->endpoint_id,
                              "native endpoint image registration missing");
            selection.emplace(selected->second);
            if (declaration.image && (declaration.image->assembly != selection->assembly ||
                                      declaration.image->common_strategy != selection->strategy))
                return refuse(HostEndpointPolicyCode::deployment, row->endpoint_id,
                              "persisted image declaration conflicts with deployment selection");
        }
        auto registered_assembly = assemblies->find(selection->assembly),
             registered_strategy = strategies->find(selection->strategy);
        if (registered_assembly == assemblies->end() || registered_strategy == strategies->end())
            return refuse(HostEndpointPolicyCode::missing_image, row->endpoint_id,
                          "native endpoint declared image not registered");
        auto const* assembly = &registered_assembly->second;
        auto const* strategy = &registered_strategy->second;
        auto policy_base = policy_url(&declaration);
        if (!policy_base)
            return refuse(HostEndpointPolicyCode::policy, row->endpoint_id,
                          "invalid model entry policy origin");
        auto origin = replay_origin(&declaration, *policy_base);
        if (!origin)
            return refuse(HostEndpointPolicyCode::digest, row->endpoint_id,
                          "native endpoint replay origin unavailable");
        // Actual selected SO performs provider and shape policy admission.
        BindingPolicyQuery input{row->provider,
                                 row->model_id,
                                 row->wire_shape,
                                 std::string(*policy_base),
                                 declaration.request_capabilities,
                                 query.minimum,
                                 query.threshold,
                                 row->auth_kind,
                                 row->transport,
                                 static_cast<std::uint64_t>(row->context_window.value_or(0)),
                                 true,
                                 row->credential_ref,
                                 ColdBindingRequest{*origin, declaration.levels,
                                                    row->supports_vision, secrets_available,
                                                    query.default_recovery_attempts}};
        auto facts = input;
        facts.credential_ref.clear();
        facts.cold.reset();
        auto checked = resolve(shape->second, *strategy, transfer::move(facts));
        if (!checked) {
            return refuse(HostEndpointPolicyCode::assembly_refused, row->endpoint_id,
                          "native shape or strategy image refused", checked.status);
        }

        if (!checked.value.valid || !checked.value.diagnostic.empty()) {
            auto diagnostic = transfer::move(checked).value.diagnostic;
            if (diagnostic.empty() || !ir::valid_utf8(diagnostic))
                diagnostic.assign("native endpoint strategy refused");
            return refuse(HostEndpointPolicyCode::policy, row->endpoint_id,
                          transfer::move(diagnostic));
        }
        input.strategy_plan.emplace(transfer::move(checked).value);
        auto policy = describe(
            HostBindingPolicyQuery{assembly->path, transfer::move(input), assembly->identity});
        if (!policy.status || !policy.value.valid || !policy.diagnostic.empty()) {
            // Preserve the selected image's existing safe typed diagnostic.
            // Never append the source row, credential reference or raw options.
            auto diagnostic = policy.diagnostic.empty() ? std::exchange(policy.value.diagnostic, {})
                                                        : std::exchange(policy.diagnostic, {});
            if (diagnostic.empty() || !ir::valid_utf8(diagnostic))
                diagnostic.assign("native endpoint assembly binding refused");
            return refuse(!policy.status ? HostEndpointPolicyCode::assembly_refused
                                         : HostEndpointPolicyCode::policy,
                          row->endpoint_id, transfer::move(diagnostic), policy.status);
        }
        if (!policy.value.cold)
            return refuse(HostEndpointPolicyCode::policy, row->endpoint_id,
                          "native model image omitted cold binding policy");
        auto source_url = std::string(*policy_base), plan_url = policy.value.cold->base_url;
        while (source_url.ends_with('/'))
            source_url.pop_back();
        while (plan_url.ends_with('/'))
            plan_url.pop_back();
        if (source_url != plan_url || policy.value.cold->history.vision != row->supports_vision)
            return refuse(HostEndpointPolicyCode::policy, row->endpoint_id,
                          "native cold binding conflicts with stored endpoint");
        if (*policy_base != row->base_url)
            policy.value.cold->base_url.assign(row->base_url);
        if (policy.value.route.physical_window && row->max_output_tokens &&
            static_cast<std::uint64_t>(*row->max_output_tokens) >
                policy.value.route.physical_window)
            return refuse(HostEndpointPolicyCode::policy, row->endpoint_id,
                          "native endpoint output exceeds physical context capacity");
        if (policy.effort_allowed)
            for (auto level = declaration.levels.cbegin(); level != declaration.levels.cend();
                 ++level)
                if (std::ranges::find(*policy.effort_allowed, *level) ==
                    policy.effort_allowed->end())
                    return refuse(HostEndpointPolicyCode::policy, row->endpoint_id,
                                  "native endpoint effort declaration exceeds assembly vocabulary");
        auto exact = declaration_digest(row);
        if (!exact)
            return refuse(HostEndpointPolicyCode::digest, row->endpoint_id,
                          "native endpoint declaration digest unavailable");
        std::string replay_key, declaration_key;
        replay_key.assign(*transfer::move(origin));
        declaration_key.assign(*transfer::move(exact));
        HostEndpointPolicyRecord record{transfer::move(declaration),
                                        shape->second,
                                        *assembly,
                                        *strategy,
                                        selection->ca,
                                        selection->direct,
                                        transfer::move(replay_key),
                                        transfer::move(declaration_key),
                                        {},
                                        transfer::move(policy)};
        auto digest = configuration_digest(&record, query.minimum, query.threshold);
        if (!digest)
            return refuse(HostEndpointPolicyCode::digest, record.declaration.persisted.endpoint_id,
                          "native endpoint configuration digest unavailable");
        record.configuration_digest.assign(*transfer::move(digest));
        result.rows.push_back(transfer::move(record));
    }
    return result;
}
}
