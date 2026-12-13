#pragma once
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
inline bool exact(p::Json const& value, std::initializer_list<std::string_view> fields) {
    if (!value.is_object() || value.size() != fields.size())
        return false;
    for (auto field : fields)
        if (!value.contains(std::string(field)))
            return false;
    return true;
}
inline bool identity(std::string_view value) {
    return !value.empty() && value.find('\0') == value.npos &&
           value.find_first_not_of(" \t\r\n\v\f") != value.npos;
}
inline std::optional<l::Turn> count(p::Json const& value) {
    if (value.is_number_unsigned())
        return value.get<l::Turn>();
    if (value.is_number_integer()) {
        auto n = value.get<std::int64_t>();
        if (n >= 0)
            return static_cast<l::Turn>(n);
    }
    return {};
}
inline std::optional<l::Line> line(p::Json const& value) {
    auto n = count(value);
    if (!n || *n > static_cast<l::Turn>(std::numeric_limits<l::Line>::max()))
        return {};
    return static_cast<l::Line>(*n);
}
inline bool text_field(p::Json const& row, char const* key, bool nonempty = true) {
    auto const& value = row[key];
    if (!value.is_string())
        return false;
    auto text = value.get<std::string>();
    return nonempty ? identity(text) : text.find('\0') == text.npos;
}
inline std::optional<l::Snapshot> snapshot(std::string key, p::Json row) {
    if (!exact(row, {"file_key", "digest", "total_lines", "complete", "created_user_turn",
                     "expires_at_user_turn", "source"}) ||
        !identity(key) || row["file_key"] != key || !text_field(row, "digest") ||
        !row["complete"].is_boolean())
        return {};
    auto total = line(row["total_lines"]);
    auto created = count(row["created_user_turn"]), expires = count(row["expires_at_user_turn"]);
    if (!total || !created || !expires ||
        (row["source"] != "delivery" && row["source"] != "mutation"))
        return {};
    return l::Snapshot{std::move(key),
                       row["digest"].get<std::string>(),
                       *total,
                       row["complete"].get<bool>(),
                       *created,
                       *expires,
                       row["source"] == "mutation" ? l::SnapshotSource::mutation
                                                   : l::SnapshotSource::delivery};
}
inline std::optional<l::Ranges> ranges(p::Json const& rows) {
    if (!rows.is_array())
        return {};
    l::Ranges out;
    out.reserve(rows.size());
    for (auto const& row : rows) {
        if (!row.is_array() || row.size() != 2)
            return {};
        auto lo = line(row[0]), hi = line(row[1]);
        if (!lo || !hi || !*lo || *hi < *lo)
            return {};
        out.emplace_back(*lo, *hi);
    }
    return out;
}
inline std::optional<l::Fragments> fragments(p::Json const& rows) {
    if (!rows.is_array())
        return {};
    l::Fragments out;
    out.reserve(rows.size());
    for (auto const& row : rows) {
        if (!row.is_array() || row.size() != 4)
            return {};
        auto a = line(row[0]), b = line(row[1]), c = line(row[2]), d = line(row[3]);
        if (!a || !b || !c || !d)
            return {};
        out.emplace_back(*a, *b, *c, *d);
    }
    return out;
}
inline std::optional<l::Lease> lease(std::string key, p::Json row) {
    if (!exact(row, {"result_id", "file_key", "digest", "total_lines", "standalone_ranges",
                     "inherited_ranges", "parent_result_ids", "empty_file", "complete_file",
                     "operation", "before_digest", "created_user_turn", "line_fragments"}) ||
        !identity(key) || row["result_id"] != key || !text_field(row, "file_key") ||
        !text_field(row, "digest") || !text_field(row, "operation") ||
        !text_field(row, "before_digest", false) || !row["empty_file"].is_boolean() ||
        !row["complete_file"].is_boolean() || !row["parent_result_ids"].is_array())
        return {};
    auto total = line(row["total_lines"]);
    auto created = count(row["created_user_turn"]);
    auto standalone = ranges(row["standalone_ranges"]), inherited = ranges(row["inherited_ranges"]);
    auto parts = fragments(row["line_fragments"]);
    if (!total || !created || !standalone || !inherited || !parts)
        return {};
    std::vector<std::string> parents;
    for (auto const& value : row["parent_result_ids"]) {
        if (!value.is_string())
            return {};
        auto parent = value.get<std::string>();
        if (!identity(parent))
            return {};
        parents.push_back(std::move(parent));
    }
    return l::Lease{std::move(key),
                    row["file_key"].get<std::string>(),
                    row["digest"].get<std::string>(),
                    *total,
                    std::move(*standalone),
                    std::move(*inherited),
                    std::move(parents),
                    row["empty_file"].get<bool>(),
                    row["complete_file"].get<bool>(),
                    row["operation"].get<std::string>(),
                    row["before_digest"].get<std::string>(),
                    *created,
                    std::move(*parts)};
}
inline Decode decode(p::Json value) {
    if (!exact(value, {"logical_execution", "turn_contexts", "result_snapshots"}))
        return Code::invalid;
    auto& logical = value["logical_execution"];
    auto& contexts = value["turn_contexts"];
    auto& results = value["result_snapshots"];
    if (!exact(logical, {"sessions"}) || !logical["sessions"].is_object() ||
        !contexts.is_object() ||
        (!exact(results, {"refs"}) && !exact(results, {"refs", "pending_retirements"})) ||
        !results["refs"].is_array())
        return Code::invalid;
    std::vector<ir::SnapshotRef> references;
    references.reserve(results["refs"].size());
    for (auto& raw : results["refs"]) {
        auto decoded = ir::decode_snapshot_reference(std::move(raw));
        auto* ref = std::get_if<ir::SnapshotRef>(&decoded);
        if (!ref)
            return Code::invalid;
        references.push_back(std::move(*ref));
    }
    std::set<std::string, std::less<>> pending;
    if (auto rows = results.find("pending_retirements"); rows != results.end()) {
        if (!rows->is_array() || rows->empty())
            return Code::invalid;
        for (auto const& row : *rows) {
            if (!row.is_string())
                return Code::invalid;
            auto id = row.get<std::string>();
            if (!pending.insert(id).second ||
                std::ranges::find(references, id, &ir::SnapshotRef::snapshot_id) ==
                    references.end())
                return Code::invalid;
        }
    }
    l::StateBundle bundle;
    auto& sessions = logical["sessions"];
    bundle.sessions.reserve(sessions.size());
    for (auto i = sessions.begin(); i != sessions.end(); ++i) {
        auto& row = i.value();
        if (!identity(i.key()) ||
            !exact(row, {"current_user_turn", "input_ids", "retention_user_turns", "snapshots",
                         "file_results", "retired"}) ||
            !row["input_ids"].is_object() || !row["snapshots"].is_object() ||
            !row["file_results"].is_object() || !row["retired"].is_boolean())
            return Code::invalid;
        auto turn = count(row["current_user_turn"]), retention = count(row["retention_user_turns"]);
        if (!turn || !retention || !*retention)
            return Code::invalid;
        l::SessionData session;
        session.id = i.key();
        session.turn = *turn;
        session.retention = *retention;
        session.retired = row["retired"].get<bool>();
        auto& inputs = row["input_ids"];
        for (auto input = inputs.begin(); input != inputs.end(); ++input) {
            auto n = count(input.value());
            if (!identity(input.key()) || !n || !*n || *n > *turn)
                return Code::invalid;
            session.inputs.emplace(input.key(), *n);
        }
        auto& snapshots = row["snapshots"];
        for (auto item = snapshots.begin(); item != snapshots.end(); ++item) {
            auto record = snapshot(item.key(), std::move(item.value()));
            if (!record)
                return Code::invalid;
            session.snapshots.emplace(item.key(), std::move(*record));
        }
        auto& leases = row["file_results"];
        for (auto item = leases.begin(); item != leases.end(); ++item) {
            auto record = lease(item.key(), std::move(item.value()));
            if (!record)
                return Code::invalid;
            session.leases.emplace(item.key(), std::move(*record));
        }
        bundle.sessions.push_back(std::move(session));
    }
    for (auto i = contexts.begin(); i != contexts.end(); ++i) {
        auto& row = i.value();
        if (!identity(i.key()) ||
            !exact(row, {"execution_lifetime_id", "input_id", "current_user_turn",
                         "retention_user_turns"}) ||
            !row["execution_lifetime_id"].is_string() || !row["input_id"].is_string())
            return Code::invalid;
        auto lifetime = row["execution_lifetime_id"].get<std::string>(),
             input = row["input_id"].get<std::string>();
        auto turn = count(row["current_user_turn"]), retention = count(row["retention_user_turns"]);
        if (!identity(lifetime) || !identity(input) || !turn || !retention || !*retention)
            return Code::invalid;
        bundle.contexts.emplace(
            i.key(), l::Context{std::move(lifetime), std::move(input), *turn, *retention});
    }
    return Restored{std::move(bundle), std::move(references), std::move(pending)};
}
inline p::Json encode_snapshots(l::Snapshots records) {
    p::Json out = p::Json::object();
    for (auto& [key, item] : records)
        out.emplace(key,
                    p::Json{{"file_key", std::move(item.file_key)},
                            {"digest", std::move(item.digest)},
                            {"total_lines", item.total_lines},
                            {"complete", item.complete},
                            {"created_user_turn", item.created},
                            {"expires_at_user_turn", item.expires},
                            {"source", item.source == l::SnapshotSource::mutation ? "mutation"
                                                                                  : "delivery"}});
    return out;
}
inline p::Json encode_leases(l::Leases records) {
    p::Json out = p::Json::object();
    for (auto& [key, item] : records)
        out.emplace(key, p::Json{{"result_id", std::move(item.result_id)},
                                 {"file_key", std::move(item.file_key)},
                                 {"digest", std::move(item.digest)},
                                 {"total_lines", item.total_lines},
                                 {"standalone_ranges", std::move(item.standalone)},
                                 {"inherited_ranges", std::move(item.inherited)},
                                 {"parent_result_ids", std::move(item.parents)},
                                 {"empty_file", item.empty_file},
                                 {"complete_file", item.complete_file},
                                 {"operation", std::move(item.operation)},
                                 {"before_digest", std::move(item.before_digest)},
                                 {"created_user_turn", item.created},
                                 {"line_fragments", std::move(item.fragments)}});
    return out;
}
inline p::Json encode(l::StateBundle bundle, std::vector<ir::SnapshotRef> references = {},
                      std::set<std::string, std::less<>> pending = {}) {
    p::Json sessions = p::Json::object(), contexts = p::Json::object();
    for (auto& session : bundle.sessions) {
        sessions.emplace(std::move(session.id),
                         p::Json{{"current_user_turn", session.turn},
                                 {"input_ids", std::move(session.inputs)},
                                 {"retention_user_turns", session.retention},
                                 {"snapshots", encode_snapshots(std::move(session.snapshots))},
                                 {"file_results", encode_leases(std::move(session.leases))},
                                 {"retired", session.retired}});
    }
    for (auto& [id, context] : bundle.contexts)
        contexts.emplace(id, p::Json{{"execution_lifetime_id", std::move(context.session)},
                                     {"input_id", std::move(context.input)},
                                     {"current_user_turn", context.turn},
                                     {"retention_user_turns", context.retention}});
    auto rows = p::Json::array();
    for (auto const& ref : references)
        rows.push_back(snapshot_row(ref));
    p::Json snapshots{{"refs", std::move(rows)}};
    if (!pending.empty())
        snapshots["pending_retirements"] = std::move(pending);
    return {{"logical_execution", {{"sessions", std::move(sessions)}}},
            {"turn_contexts", std::move(contexts)},
            {"result_snapshots", std::move(snapshots)}};
}
}
