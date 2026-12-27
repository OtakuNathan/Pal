#pragma once
#include "endpoint_configuration_service.hpp"
#include "replay_catalogue.hpp"

namespace pal::native_v1::model::mount_options {
inline constexpr unsigned contract_version = 1;
struct Input {
    bool valid = true;
    std::string cold_options, origin, compact_scope;
    replay::Binding target;
    std::vector<replay::Binding> ordered;
    std::vector<std::pair<std::string, std::string>> aliases;
    bool allow_anthropic_carrier = false, allow_response_carrier = false;
};
enum class Code { ok, invalid, replay_conflict };
struct Receipt {
    Code code = Code::invalid;
    std::string options;
};
inline Receipt compile(Input input) {
    if (!input.valid || !replay_catalogue::digest(input.origin) || input.target.endpoint.empty() ||
        input.target.model.empty() || input.target.shape.empty() || input.compact_scope.empty())
        return {};
    auto parsed = ir::parse_json(input.cold_options);
    auto* data = std::get_if<ir::Json>(&parsed);
    if (!data || !data->is_object())
        return {};
    if (!input.allow_anthropic_carrier)
        data->erase("anthropic_keepalive");
    if (!input.allow_response_carrier)
        data->erase("response_keepalive");
    if (auto compact = data->find("compact_cache_marker_policy"); compact != data->end()) {
        if (!compact->is_object() || !compact->contains("empty_scope") ||
            !(*compact)["empty_scope"].is_string())
            return {};
        (*compact)["empty_scope"] = std::move(input.compact_scope);
    }
    replay::Policy policy{std::move(input.target), std::move(input.origin), {}, {}, {}, false};
    for (auto& row : input.ordered) {
        if (row.endpoint.empty() || row.model.empty() || row.shape.empty())
            return {};
        policy.accepted.insert(std::move(row));
    }
    std::set<std::string, std::less<>> declared;
    for (auto& [name, origin] : input.aliases) {
        if (name.empty() || !replay_catalogue::digest(origin) || !declared.insert(name).second)
            return {};
        if (origin == policy.origin)
            policy.aliases.insert(std::move(name));
    }
    if (!bind_catalogue_replay(&*data, &policy))
        return {Code::replay_conflict};
    if (ir::validate_wire_json(&*data))
        return {};
    return {Code::ok, data->dump()};
}
}
