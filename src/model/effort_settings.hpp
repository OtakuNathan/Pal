#pragma once
#include "../include/pal_native/drain.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "settings_store.hpp"
#include "request_policy.hpp"
#include "pal_native/json_values.hpp"

namespace pal::native_v1::model::settings {
// Read/resolve/default repair on the same storage owner lane. The model
// supplies its declared/allowed levels; this code owns no provider policy.
inline EffortResolution resolve_effort(Store* store, EffortQuery query) {
    if (query.endpoint.empty() || detail::strip(query.endpoint) != query.endpoint ||
        (query.persist && query.timestamp.empty()))
        return {{Code::invalid}};
    auto current = store->read({{Kind::effort, query.endpoint}});
    if (!current)
        return {transfer::move(current)};
    if (current.value && !ir::valid_utf8(*current.value))
        return {{Code::invalid}};
    auto normalized = current.value ? detail::strip(*current.value) : std::string{};
    for (auto ch = normalized.begin(); ch != normalized.end(); ++ch)
        if (*ch >= 'A' && *ch <= 'Z')
            *ch = static_cast<char>(*ch - 'A' + 'a');
    auto decision = policy::resolve_effort_setting(
        {std::exchange(query.declared, {}), std::exchange(query.allowed, {}),
         transfer::move(normalized), std::exchange(query.default_level, {})});
    if (decision.code != policy::EffortSettingCode::ok)
        return {{}, false};
    if (query.persist && decision.needs_persistence && decision.effective) {
        auto key = "think_level:" + query.endpoint;
        // The same CAS batch already used for a plugin's settings transaction
        // prevents default repair from overwriting a concurrently edited value.
        auto storage = store->batch({{{key, transfer::move(current).value}},
                                     {{transfer::move(key), *decision.effective}},
                                     transfer::move(query).timestamp});
        if (!storage)
            return {transfer::move(storage)};
        return {transfer::move(storage), true, std::exchange(decision.effective, {}),
                decision.needs_persistence};
    }
    return {{}, true, std::exchange(decision.effective, {}), decision.needs_persistence};
}
// Preserve the previous ordered per-setting semantics: stop on first
// refusal, retaining any earlier committed default repairs.
inline EffortBatchResolution resolve_effort_batch(Store* store, EffortBatchQuery query) {
    EffortBatchResolution result;
    result.entries.reserve(query.entries.size());
    for (auto item : transfer::Drain{transfer::move(query).entries}) {
        auto resolved = resolve_effort(store, transfer::move(item));
        bool stopped = !resolved.storage || !resolved.declaration_valid;
        result.entries.push_back(transfer::move(resolved));
        if (stopped)
            break;
    }
    return result;
}

}
