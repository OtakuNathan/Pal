#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "../execution/logical_state.hpp"
#include "../persistence/journal.hpp"
#include "snapshot_custody.hpp"
#include <limits>

namespace pal::native_v1::bootstrap::execution_clock {
// The independent ordinary-text host has no tool/permission owner. Adopt
// serialized logical lifetime data using the actual logical Store.
// No read, file mutation or grant API is exported by this passive composition.
// Physical result references are captured only through the recovered Ledger.
namespace l = execution::logical;
namespace p = persistence;
enum class Code { invalid, requires_result_owner };
struct Restored {
    l::StateBundle logical;
    std::vector<ir::SnapshotRef> references;
    std::set<std::string, std::less<>> pending_retirements;
};
using Decode = std::variant<Restored, Code>;
inline bool exact(p::Json const* value, std::initializer_list<std::string_view> fields) {
    if (!value->is_object() || value->size() != fields.size())
        return false;
    for (auto field : fields)
        if (!value->contains(std::string(field)))
            return false;
    return true;
}
inline bool identity(std::string_view value) {
    return !value.empty() && value.find('\0') == value.npos &&
           value.find_first_not_of(" \t\r\n\v\f") != value.npos;
}
inline std::optional<l::Turn> count(p::Json const* value) {
    if (value->is_number_unsigned())
        return value->get<l::Turn>();
    if (value->is_number_integer()) {
        auto n = value->get<std::int64_t>();
        if (n >= 0)
            return static_cast<l::Turn>(n);
    }
    return {};
}
inline std::optional<l::Line> line(p::Json const* value) {
    auto n = count(value);
    if (!n || *n > static_cast<l::Turn>(std::numeric_limits<l::Line>::max()))
        return {};
    return static_cast<l::Line>(*n);
}
inline bool text_field(p::Json const* row, char const* key, bool nonempty) {
    auto const* value = &(*row)[key];
    if (!value->is_string())
        return false;
    auto text = value->get<std::string>();
    return nonempty ? identity(text) : text.find('\0') == text.npos;
}
inline std::optional<l::Snapshot> snapshot(std::string key, p::Json row) {
    if (!exact(&row, {"file_key", "digest", "total_lines", "complete", "created_user_turn",
                      "expires_at_user_turn", "source"}) ||
        !identity(key) || row["file_key"] != key || !text_field(&row, "digest", true) ||
        !row["complete"].is_boolean())
        return {};
    auto total = line(&row["total_lines"]);
    auto created = count(&row["created_user_turn"]), expires = count(&row["expires_at_user_turn"]);
    if (!total || !created || !expires ||
        (row["source"] != "delivery" && row["source"] != "mutation"))
        return {};
    return l::Snapshot{transfer::move(key),
                       row["digest"].get<std::string>(),
                       *total,
                       row["complete"].get<bool>(),
                       *created,
                       *expires,
                       row["source"] == "mutation" ? l::SnapshotSource::mutation
                                                   : l::SnapshotSource::delivery};
}
inline std::optional<l::Ranges> ranges(p::Json const* rows) {
    if (!rows->is_array())
        return {};
    l::Ranges out;
    out.reserve(rows->size());
    for (auto row = (*rows).cbegin(); row != (*rows).cend(); ++row) {
        if (!row->is_array() || row->size() != 2)
            return {};
        auto lo = line(&(*row)[0]), hi = line(&(*row)[1]);
        if (!lo || !hi || !*lo || *hi < *lo)
            return {};
        out.emplace_back(*lo, *hi);
    }
    return out;
}
inline std::optional<l::Fragments> fragments(p::Json const* rows) {
    if (!rows->is_array())
        return {};
    l::Fragments out;
    out.reserve(rows->size());
    for (auto row = (*rows).cbegin(); row != (*rows).cend(); ++row) {
        if (!row->is_array() || row->size() != 4)
            return {};
        auto a = line(&(*row)[0]), b = line(&(*row)[1]), c = line(&(*row)[2]), d = line(&(*row)[3]);
        if (!a || !b || !c || !d)
            return {};
        out.emplace_back(*a, *b, *c, *d);
    }
    return out;
}
struct LeaseRecord {
    p::Json row;
    std::optional<l::Lease> read(std::string key) {
        if (!exact(&row, {"result_id", "file_key", "digest", "total_lines", "standalone_ranges",
                          "inherited_ranges", "parent_result_ids", "empty_file", "complete_file",
                          "operation", "before_digest", "created_user_turn", "line_fragments"}) ||
            !identity(key) || row["result_id"] != key || !text_field(&row, "file_key", true) ||
            !text_field(&row, "digest", true) || !text_field(&row, "operation", true) ||
            !text_field(&row, "before_digest", false) || !row["empty_file"].is_boolean() ||
            !row["complete_file"].is_boolean() || !row["parent_result_ids"].is_array())
            return {};
        auto total = line(&row["total_lines"]);
        auto created = count(&row["created_user_turn"]);
        auto standalone = ranges(&row["standalone_ranges"]),
             inherited = ranges(&row["inherited_ranges"]);
        auto parts = fragments(&row["line_fragments"]);
        if (!total || !created || !standalone || !inherited || !parts)
            return {};
        std::vector<std::string> parents;
        for (auto value = row["parent_result_ids"].cbegin();
             value != row["parent_result_ids"].cend(); ++value) {
            if (!value->is_string())
                return {};
            auto parent = value->get<std::string>();
            if (!identity(parent))
                return {};
            parents.push_back(transfer::move(parent));
        }
        return l::Lease{transfer::move(key),
                        row["file_key"].get<std::string>(),
                        row["digest"].get<std::string>(),
                        *total,
                        *transfer::move(standalone),
                        *transfer::move(inherited),
                        transfer::move(parents),
                        row["empty_file"].get<bool>(),
                        row["complete_file"].get<bool>(),
                        row["operation"].get<std::string>(),
                        row["before_digest"].get<std::string>(),
                        *created,
                        *transfer::move(parts)};
    }
};
inline std::optional<l::Lease> lease(std::string key, p::Json row) {
    return LeaseRecord{transfer::move(row)}.read(transfer::move(key));
}
struct CheckpointData {
    p::Json value;
    Decode restore() {
        if (!exact(&value, {"logical_execution", "turn_contexts", "result_snapshots"}))
            return Code::invalid;
        auto* logical = &value["logical_execution"];
        auto* contexts = &value["turn_contexts"];
        auto* results = &value["result_snapshots"];
        if (!exact(logical, {"sessions"}) || !(*logical)["sessions"].is_object() ||
            !contexts->is_object() ||
            (!exact(results, {"refs"}) && !exact(results, {"refs", "pending_retirements"})) ||
            !(*results)["refs"].is_array())
            return Code::invalid;
        std::vector<ir::SnapshotRef> references;
        references.reserve((*results)["refs"].size());
        for (auto it = (*results)["refs"].begin(); it != (*results)["refs"].end(); ++it) {
            auto raw = std::exchange(*it, {});
            auto decoded = ir::decode_snapshot_reference(transfer::move(raw));
            auto* ref = std::get_if<ir::SnapshotRef>(&decoded);
            if (!ref)
                return Code::invalid;
            references.push_back(std::get<ir::SnapshotRef>(transfer::move(decoded)));
        }
        std::set<std::string, std::less<>> pending;
        if (auto rows = results->find("pending_retirements"); rows != results->end()) {
            if (!rows->is_array() || rows->empty())
                return Code::invalid;
            for (auto row = (*rows).cbegin(); row != (*rows).cend(); ++row) {
                if (!row->is_string())
                    return Code::invalid;
                auto id = row->get<std::string>();
                if (!pending.insert(id).second ||
                    std::ranges::find(references, id, &ir::SnapshotRef::snapshot_id) ==
                        references.end())
                    return Code::invalid;
            }
        }
        l::StateBundle bundle;
        auto* sessions = &(*logical)["sessions"];
        bundle.sessions.reserve(sessions->size());
        for (auto i = sessions->begin(); i != sessions->end(); ++i) {
            auto* row = &i.value();
            if (!identity(i.key()) ||
                !exact(row, {"current_user_turn", "input_ids", "retention_user_turns", "snapshots",
                             "file_results", "retired"}) ||
                !(*row)["input_ids"].is_object() || !(*row)["snapshots"].is_object() ||
                !(*row)["file_results"].is_object() || !(*row)["retired"].is_boolean())
                return Code::invalid;
            auto turn = count(&(*row)["current_user_turn"]),
                 retention = count(&(*row)["retention_user_turns"]);
            if (!turn || !retention || !*retention)
                return Code::invalid;
            l::SessionData session;
            session.id.assign(i.key());
            session.turn = *turn;
            session.retention = *retention;
            session.retired = (*row)["retired"].get<bool>();
            auto* inputs = &(*row)["input_ids"];
            for (auto input = inputs->begin(); input != inputs->end(); ++input) {
                auto n = count(&input.value());
                if (!identity(input.key()) || !n || !*n || *n > *turn)
                    return Code::invalid;
                session.inputs.emplace(input.key(), *n);
            }
            auto* snapshots = &(*row)["snapshots"];
            for (auto item = snapshots->begin(); item != snapshots->end(); ++item) {
                auto record = snapshot(item.key(), std::exchange(item.value(), {}));
                if (!record)
                    return Code::invalid;
                session.snapshots.emplace(item.key(), *transfer::move(record));
            }
            auto* leases = &(*row)["file_results"];
            for (auto item = leases->begin(); item != leases->end(); ++item) {
                auto record = lease(item.key(), std::exchange(item.value(), {}));
                if (!record)
                    return Code::invalid;
                session.leases.emplace(item.key(), *transfer::move(record));
            }
            bundle.sessions.push_back(transfer::move(session));
        }
        for (auto i = contexts->begin(); i != contexts->end(); ++i) {
            auto* row = &i.value();
            if (!identity(i.key()) ||
                !exact(row, {"execution_lifetime_id", "input_id", "current_user_turn",
                             "retention_user_turns"}) ||
                !(*row)["execution_lifetime_id"].is_string() || !(*row)["input_id"].is_string())
                return Code::invalid;
            auto lifetime = (*row)["execution_lifetime_id"].get<std::string>(),
                 input = (*row)["input_id"].get<std::string>();
            auto turn = count(&(*row)["current_user_turn"]),
                 retention = count(&(*row)["retention_user_turns"]);
            if (!identity(lifetime) || !identity(input) || !turn || !retention || !*retention)
                return Code::invalid;
            bundle.contexts.emplace(i.key(), l::Context{transfer::move(lifetime),
                                                        transfer::move(input), *turn, *retention});
        }
        return Restored{transfer::move(bundle), transfer::move(references),
                        transfer::move(pending)};
    }
};
inline Decode decode(p::Json value) {
    return CheckpointData{transfer::move(value)}.restore();
}
inline p::Json encode_snapshots(l::Snapshots records) {
    p::Json out = p::Json::object();
    for (auto it = records.begin(); it != records.end(); ++it)
        out.emplace(it->first, p::Json{{"file_key", std::exchange(it->second.file_key, {})},
                                       {"digest", std::exchange(it->second.digest, {})},
                                       {"total_lines", it->second.total_lines},
                                       {"complete", it->second.complete},
                                       {"created_user_turn", it->second.created},
                                       {"expires_at_user_turn", it->second.expires},
                                       {"source", it->second.source == l::SnapshotSource::mutation
                                                      ? "mutation"
                                                      : "delivery"}});
    return out;
}
inline p::Json encode_leases(l::Leases records) {
    p::Json out = p::Json::object();
    for (auto it = records.begin(); it != records.end(); ++it)
        out.emplace(it->first,
                    p::Json{{"result_id", std::exchange(it->second.result_id, {})},
                            {"file_key", std::exchange(it->second.file_key, {})},
                            {"digest", std::exchange(it->second.digest, {})},
                            {"total_lines", it->second.total_lines},
                            {"standalone_ranges", std::exchange(it->second.standalone, {})},
                            {"inherited_ranges", std::exchange(it->second.inherited, {})},
                            {"parent_result_ids", std::exchange(it->second.parents, {})},
                            {"empty_file", it->second.empty_file},
                            {"complete_file", it->second.complete_file},
                            {"operation", std::exchange(it->second.operation, {})},
                            {"before_digest", std::exchange(it->second.before_digest, {})},
                            {"created_user_turn", it->second.created},
                            {"line_fragments", std::exchange(it->second.fragments, {})}});
    return out;
}
inline p::Json encode(l::StateBundle bundle, std::vector<ir::SnapshotRef> references,
                      std::set<std::string, std::less<>> pending) {
    p::Json sessions = p::Json::object(), contexts = p::Json::object();
    for (auto session = bundle.sessions.begin(); session != bundle.sessions.end(); ++session) {
        sessions.emplace(
            std::exchange(session->id, {}),
            p::Json{{"current_user_turn", session->turn},
                    {"input_ids", std::exchange(session->inputs, {})},
                    {"retention_user_turns", session->retention},
                    {"snapshots", encode_snapshots(std::exchange(session->snapshots, {}))},
                    {"file_results", encode_leases(std::exchange(session->leases, {}))},
                    {"retired", session->retired}});
    }
    for (auto it = bundle.contexts.begin(); it != bundle.contexts.end(); ++it)
        contexts.emplace(it->first,
                         p::Json{{"execution_lifetime_id", std::exchange(it->second.session, {})},
                                 {"input_id", std::exchange(it->second.input, {})},
                                 {"current_user_turn", it->second.turn},
                                 {"retention_user_turns", it->second.retention}});
    auto rows = p::Json::array();
    for (auto ref = references.cbegin(); ref != references.cend(); ++ref)
        rows.push_back(snapshot_row(&*ref));
    p::Json snapshots{{"refs", transfer::move(rows)}};
    if (!pending.empty())
        wire_json::put(&snapshots, "pending_retirements", transfer::move(pending));
    return {{"logical_execution", {{"sessions", transfer::move(sessions)}}},
            {"turn_contexts", transfer::move(contexts)},
            {"result_snapshots", transfer::move(snapshots)}};
}
inline p::Json encode(l::StateBundle bundle, std::vector<ir::SnapshotRef> references) {
    return encode(transfer::move(bundle), transfer::move(references), {});
}

}
