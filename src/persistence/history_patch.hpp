#pragma once
#include "values.hpp"

namespace pal::native_v1::persistence {
// Ephemeral revision identity belongs to the journal lane. Its peer's
// receipt is only an export hint; partial writes must match this exact base.
struct HistoryStats {
    std::uint64_t token;
    std::size_t nodes, bytes;
};
struct HistoryCursor {
    std::uint64_t table = 0;
    Json keys;
    std::map<std::string, HistoryStats, std::less<>> stats;
};
struct HistoryPatch {
    Json shell, operations;
    std::vector<std::pair<std::string, Json>> updates;
    std::vector<std::string> removed;
    HistoryCursor cursor;
    bool partial = false;
    bool force_base = false;
};
inline bool shell_touches_records_ancestor(Json const& operations) noexcept {
    static constexpr std::string_view prefix[] = {"modules", "memory", "payload", "turn_records"};
    if (!operations.is_array())
        return true;
    for (auto const& op : operations) {
        if (!op.is_array() || op.size() < 2 || !op[1].is_array())
            return true;
        auto const& path = op[1];
        if (path.empty() || path.size() > 4)
            continue;
        bool matches = true;
        for (std::size_t i = 0; i < path.size(); ++i)
            if (!path[i].is_string() || path[i].get_ref<std::string const&>() != prefix[i]) {
                matches = false;
                break;
            }
        if (matches)
            return true;
    }
    return false;
}
inline Json history_shell(Json const& indexed) {
    Json shell = Json::object();
    for (auto it = indexed.begin(); it != indexed.end(); ++it) {
        if (it.key() != "modules") {
            shell.emplace(it.key(), Json(it.value()));
            continue;
        }
        auto modules = Json::object();
        for (auto mod = it->begin(); mod != it->end(); ++mod) {
            if (mod.key() != "memory") {
                modules.emplace(mod.key(), Json(mod.value()));
                continue;
            }
            auto memory = Json::object();
            for (auto field = mod->begin(); field != mod->end(); ++field) {
                if (field.key() != "payload") {
                    memory.emplace(field.key(), Json(field.value()));
                    continue;
                }
                auto payload = Json::object();
                for (auto part = field->begin(); part != field->end(); ++part)
                    payload.emplace(part.key(), part.key() == "turn_records" ? Json::object()
                                                                             : Json(part.value()));
                memory.emplace(field.key(), std::move(payload));
            }
            modules.emplace(mod.key(), std::move(memory));
        }
        shell.emplace(it.key(), std::move(modules));
    }
    return shell;
}
inline Outcome<HistoryPatch> prepare_history(Json shell, Json capture, Json const& indexed,
                                             HistoryCursor const& previous, bool base) {
    if (!capture.is_object() || capture.size() != 5 || !capture.contains("table") ||
        !capture.contains("prior_table") || !capture.contains("keys") ||
        !capture.contains("prior") || !capture.contains("changed"))
        return {{Code::invalid}};
    auto& table = capture["table"];
    auto& prior_table = capture["prior_table"];
    auto& keys = capture["keys"];
    auto& prior = capture["prior"];
    auto& changed = capture["changed"];
    if (!unsigned_number(table) || !table.get<std::uint64_t>() || !unsigned_number(prior_table) ||
        !keys.is_array() || !prior.is_array() || !changed.is_array())
        return {{Code::invalid}};
    auto number = table.get<std::uint64_t>();
    bool partial = prior_table.get<std::uint64_t>() != 0;
    if (partial && (prior_table != table || previous.table != number || prior != previous.keys))
        return {{Code::stale}};
    if (!partial && !prior.empty())
        return {{Code::invalid}};
    auto* old_payload = memory_payload(indexed);
    if (partial && (!old_payload || !old_payload->contains("turn_records") ||
                    !old_payload->at("turn_records").is_object()))
        return {{Code::invalid}};
    auto* payload = memory_payload(shell);
    if (!payload || !payload->contains("turn_records") || !payload->at("turn_records").empty())
        return {{Code::invalid}};
    HistoryPatch patch{std::move(shell), Json::array(), {}, {}, {number, {}, {}}, partial};
    payload = memory_payload(patch.shell);
    std::set<std::string> required;
    auto order = Json::array();
    for (auto const& key : keys) {
        if (!key.is_array() || key.size() != 2 || !key[0].is_string() || !unsigned_number(key[1]) ||
            !key[1].get<std::uint64_t>())
            return {{Code::invalid}};
        auto id = key[0].get<std::string>();
        auto token = key[1].get<std::uint64_t>();
        auto old = previous.stats.find(id);
        bool same = partial && old != previous.stats.end() && old->second.token == token;
        if (id.empty() ||
            !patch.cursor.stats.emplace(id, same ? old->second : HistoryStats{token, 0, 0}).second)
            return {{Code::invalid}};
        if (!same)
            required.insert(id);
        order.push_back(std::move(id));
    }
    for (auto& turn : changed) {
        auto record = index_turn(std::move(turn));
        if (!record.failure.ok())
            return {record.failure};
        auto id = record.value["turn_id"].get<std::string>();
        if (!required.erase(id))
            return {{Code::invalid}};
        std::size_t nodes = 0;
        if (!plain_json_impl(record.value, 5, nodes))
            return {{Code::invalid}};
        auto& stats = patch.cursor.stats.find(id)->second;
        // Include maximum encoded string-key overhead in aggregate bounds.
        stats.bytes = Json::to_msgpack(record.value).size() + id.size() + 5;
        stats.nodes = nodes;
        patch.updates.emplace_back(std::move(id), std::move(record.value));
    }
    if (!required.empty())
        return {{Code::invalid}};
    (*payload)["turn_order"] = std::move(order);
    patch.cursor.keys = std::move(keys);
    std::size_t nodes = 0;
    if (!plain_json_impl(patch.shell, 0, nodes))
        return {{Code::invalid}};
    auto bytes = Json::to_msgpack(patch.shell).size() + 5;
    if (bytes > max_record)
        return {{Code::overflow}};
    for (auto const& [id, stats] : patch.cursor.stats) {
        if (stats.nodes > max_nodes - nodes || bytes > max_record ||
            stats.bytes > max_record - bytes)
            return {{Code::overflow}};
        nodes += stats.nodes;
        bytes += stats.bytes;
    }
    if (!partial) {
        auto& records = (*payload)["turn_records"];
        for (auto& [id, value] : patch.updates)
            records.emplace(std::move(id), std::move(value));
        patch.updates.clear();
        if (!base)
            patch.operations = delta(indexed, patch.shell);
        return {{}, std::move(patch)};
    }
    // The hot path compares the shell and only changed records. The stable
    // record tree is never copied, visited, or serialized.
    auto const& old_records = old_payload->at("turn_records");
    for (auto const& [id, stats] : previous.stats)
        if (!patch.cursor.stats.contains(id))
            patch.removed.push_back(id);
    auto materialize = [&]() -> Failure {
        auto& records = (*payload)["turn_records"];
        for (auto const& [id, stats] : patch.cursor.stats) {
            auto update = std::find_if(patch.updates.begin(), patch.updates.end(),
                                       [&](auto const& entry) { return entry.first == id; });
            if (update != patch.updates.end())
                records.emplace(std::move(update->first), std::move(update->second));
            else {
                auto old = old_records.find(id);
                if (old == old_records.end())
                    return {Code::invalid};
                records.emplace(id, Json(*old));
            }
        }
        patch.updates.clear();
        patch.operations = Json::array();
        patch.partial = false;
        return {};
    };
    if (base) {
        // An explicit rebase is a cold operation. Materialize only here.
        if (auto fault = materialize(); !fault.ok())
            return {fault};
        return {{}, std::move(patch)};
    }
    patch.operations = delta(history_shell(indexed), patch.shell);
    // A shell diff that replaces turn_records or any ancestor would overwrite
    // unchanged turns with the shell's empty turn_records map. Promote to a
    // full materialized base record instead.
    if (shell_touches_records_ancestor(patch.operations)) {
        if (auto fault = materialize(); !fault.ok())
            return {fault};
        patch.force_base = true;
        return {{}, std::move(patch)};
    }
    Path prefix{"modules", "memory", "payload", "turn_records"};
    for (auto const& id : patch.removed) {
        auto path = prefix;
        path.push_back(id);
        patch.operations.push_back(
            Json::array({static_cast<unsigned>(DeltaKind::erase), std::move(path)}));
    }
    for (auto const& [id, value] : patch.updates) {
        auto path = prefix;
        path.push_back(id);
        auto old = old_records.find(id);
        if (old == old_records.end())
            patch.operations.push_back(
                Json::array({static_cast<unsigned>(DeltaKind::set), std::move(path), value}));
        else
            changes(*old, value, path, patch.operations);
    }
    return {{}, std::move(patch)};
}
inline void reserve_history(Json& indexed, HistoryPatch const& patch) {
    if (!patch.partial)
        return;
    if (auto* old = memory_payload(indexed)) {
        auto& records = (*old)["turn_records"].get_ref<Json::object_t&>();
        records.reserve(records.size() + patch.updates.size());
    }
}
// After fsync the pre-reserved map storage takes moved entries without
// allocation; no callback or borrowed value escapes the storage owner.
inline void install_history(Json& indexed, HistoryPatch patch) noexcept {
    if (patch.partial) {
        auto* old = memory_payload(indexed);
        auto* current = memory_payload(patch.shell);
        auto& records = (*old)["turn_records"].get_ref<Json::object_t&>();
        for (auto const& id : patch.removed)
            records.erase(id);
        for (auto& [id, value] : patch.updates) {
            if (auto found = records.find(id); found != records.end())
                found->second = std::move(value);
            else
                records.emplace_back(std::move(id), std::move(value));
        }
        (*current)["turn_records"] = std::move((*old)["turn_records"]);
    }
    indexed = std::move(patch.shell);
}
}
