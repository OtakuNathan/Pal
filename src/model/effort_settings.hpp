#pragma once
#include "settings_store.hpp"
#include "request_policy.hpp"
#include "pal_native/json_values.hpp"

namespace pal::native_v1::model::settings {
// Read/resolve/default repair on the same storage owner lane. The model
// supplies its declared/allowed levels; this code owns no provider policy.
inline EffortResolution resolve_effort(Store& store, EffortQuery query) {
    if (query.endpoint.empty() || detail::strip(query.endpoint) != query.endpoint ||
        (query.persist && query.timestamp.empty()))
        return {{Code::invalid}};
    auto current = store.read({{Kind::effort, query.endpoint}});
    if (!current)
        return {std::move(current)};
    if (current.value && !ir::valid_utf8(*current.value))
        return {{Code::invalid}};
    auto normalized = current.value ? detail::strip(*current.value) : std::string{};
    for (auto& ch : normalized)
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch - 'A' + 'a');
    auto decision =
        policy::resolve_effort_setting({std::move(query.declared), std::move(query.allowed),
                                        std::move(normalized), std::move(query.default_level)});
    if (decision.code != policy::EffortSettingCode::ok)
        return {{}, false};
    Reply storage;
    if (query.persist && decision.needs_persistence && decision.effective) {
        auto key = "think_level:" + query.endpoint;
        // The same CAS batch already used for a plugin's settings transaction
        // prevents default repair from overwriting a concurrently edited value.
        storage = store.batch({{{key, std::move(current.value)}},
                               {{std::move(key), *decision.effective}},
                               std::move(query.timestamp)});
        if (!storage)
            return {std::move(storage)};
    }
    return {std::move(storage), true, std::move(decision.effective), decision.needs_persistence};
}
// Preserve the previous ordered per-setting semantics: stop on first
// refusal, retaining any earlier committed default repairs.
inline EffortBatchResolution resolve_effort_batch(Store& store, EffortBatchQuery query) {
    EffortBatchResolution result;
    result.entries.reserve(query.entries.size());
    for (auto& item : query.entries) {
        auto resolved = resolve_effort(store, std::move(item));
        bool stopped = !resolved.storage || !resolved.declaration_valid;
        result.entries.push_back(std::move(resolved));
        if (stopped)
            break;
    }
    return result;
}

}
