#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/transfer.hpp"
#include "auth_change.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include "../persistence/legacy_display.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <variant>
#include <vector>
#include <algorithm>

namespace pal::native_v1::channel::endpoint_data {
// Fixed channel record operations: metadata only, no transport or reply authority.
enum class Code { ok, invalid, unavailable, busy, storage };
enum class Extent { not_applied, committed, rolled_back, unknown };
struct Status {
    Code code = Code::ok;
    int system{}, cleanup{};
    Extent extent = Extent::not_applied;
    bool ok() const noexcept {
        return code == Code::ok;
    }
};
struct Row {
    std::string id, kind, binding;
    bool enabled = true;
    std::optional<std::int64_t> max_chars{};
    std::optional<std::string> parse_mode{};
    bool segment = false, preserve = true, typing = false, receipt = false, edit = false;
    std::string metadata = "{}", policy = "{}", created, updated;
    std::optional<std::string> detached{};
};
struct Get {
    std::string id;
};
struct List {
    std::optional<std::string> kind;
    bool enabled_only;
};
struct Find {
    std::string kind, binding;
};
struct Patch {
    std::string id, timestamp;
    std::optional<std::string> kind, binding;
    std::optional<bool> enabled;
    std::optional<std::optional<std::int64_t>> max_chars;
    std::optional<std::optional<std::string>> parse_mode;
    std::optional<bool> segment, preserve, typing, receipt, edit;
    std::optional<std::string> metadata, policy;
    std::optional<std::optional<std::string>> detached;
};
struct Enabled {
    std::string id, timestamp;
    bool value;
};
struct Attached {
    std::string id, timestamp;
    std::optional<std::string> detached;
};
struct Merge {
    std::string id, timestamp, metadata;
};
using Command = std::variant<Get, List, Find, Patch, Enabled, Attached, Merge>;
struct Reply {
    Status status{};
    std::vector<Row> rows{};
};
namespace json = persistence::legacy_display;
inline bool text(std::string_view value, bool required) {
    return (!required || !value.empty()) && value.find('\0') == value.npos;
}
inline bool text(std::string_view value) {
    return text(value, true);
}

inline std::optional<json::Node> object(std::string_view value) {
    auto result = json::parse(value);
    if (!result || result->kind != json::Kind::object ||
        result->children.size() != result->keys.size())
        return {};
    for (std::size_t i = 0; i < result->keys.size(); ++i)
        if (std::find(result->keys.begin(), result->keys.begin() + static_cast<std::ptrdiff_t>(i),
                      result->keys[i]) != result->keys.begin() + static_cast<std::ptrdiff_t>(i))
            return {};
    return result;
}
inline std::optional<std::string> merge(std::string base, std::string incoming) {
    auto before = object(base), patch = object(incoming);
    if (!before || !patch)
        return {};
    std::string out = "{";
    auto add = [out = &out](std::string_view key, std::string_view raw, json::Node const* node) {
        if (out->size() > 1)
            *out += ',';
        *out += nlohmann::ordered_json(key).dump();
        *out += ':';
        *out += raw.substr(node->first, node->last - node->first);
    };
    for (std::size_t i = 0; i < before->keys.size(); ++i) {
        std::string_view key = before->keys[i];
        auto found = std::find(patch->keys.begin(), patch->keys.end(), key);
        if (found == patch->keys.end())
            add(key, base, &before->children[i]);
        else
            add(key, incoming,
                &patch->children[static_cast<std::size_t>(found - patch->keys.begin())]);
    }
    for (std::size_t i = 0; i < patch->keys.size(); ++i)
        if (std::find(before->keys.begin(), before->keys.end(), patch->keys[i]) ==
            before->keys.end())
            add(patch->keys[i], incoming, &patch->children[i]);
    out += '}';
    return out;
}
inline Status failure(int code) {
    int primary = code & 0xff;
    return {primary == SQLITE_BUSY || primary == SQLITE_LOCKED ? Code::busy : Code::storage, code};
}
inline constexpr char columns[] =
    "endpoint_id,channel_kind,binding_key,enabled,max_message_chars,preferred_parse_mode,"
    "segment_by_default,preserve_code_blocks,supports_typing,supports_receipt_marker,supports_message_edit,binding_metadata,send_policy_blob,created_at,updated_at,detached_at";
inline std::optional<Row> read(sqlite3_stmt* stmt) {
    std::array values{sqlite::column_text(stmt, 0),  sqlite::column_text(stmt, 1),
                      sqlite::column_text(stmt, 2),  sqlite::column_text(stmt, 5),
                      sqlite::column_text(stmt, 11), sqlite::column_text(stmt, 12),
                      sqlite::column_text(stmt, 13), sqlite::column_text(stmt, 14),
                      sqlite::column_text(stmt, 15)};
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (!values[i].valid || (!values[i].value && i != 3 && i != 8))
            return {};
    }
    std::array<bool, 6> flags;
    constexpr int flag_indices[]{3, 6, 7, 8, 9, 10};
    for (std::size_t i = 0; i < flags.size(); ++i) {
        if (sqlite3_column_type(stmt, flag_indices[i]) != SQLITE_INTEGER)
            return {};
        auto n = sqlite3_column_int64(stmt, flag_indices[i]);
        if (n != 0 && n != 1)
            return {};
        flags[i] = n != 0;
    }
    std::optional<std::int64_t> limit;
    if (sqlite3_column_type(stmt, 4) == SQLITE_INTEGER)
        limit.emplace(sqlite3_column_int64(stmt, 4));
    else if (sqlite3_column_type(stmt, 4) != SQLITE_NULL)
        return {};
    if (!text(*values[0].value) || !text(*values[1].value) || !text(*values[2].value, false) ||
        !object(*values[4].value) || !object(*values[5].value))
        return {};
    return Row{std::exchange(*values[0].value, {}),
               std::exchange(*values[1].value, {}),
               std::exchange(*values[2].value, {}),
               flags[0],
               limit,
               std::exchange(values[3].value, {}),
               flags[1],
               flags[2],
               flags[3],
               flags[4],
               flags[5],
               std::exchange(*values[4].value, {}),
               std::exchange(*values[5].value, {}),
               std::exchange(*values[6].value, {}),
               std::exchange(*values[7].value, {}),
               std::exchange(values[8].value, {})};
}
class Owner final {
    using Param = std::variant<std::string, std::int64_t, std::nullptr_t>;
    using Params = std::vector<Param>;
    std::string path_;
    static Param optional(std::optional<std::string> value) {
        return value ? Param(transfer::move(value).value()) : Param(nullptr);
    }
    static Param optional(std::optional<std::int64_t> value) {
        return value ? Param(*value) : Param(nullptr);
    }
    static std::variant<sqlite::Statement, Status> prepare(sqlite3* db, std::string sql,
                                                           Params values) {
        sqlite3_stmt* raw = nullptr;
        auto code = sqlite3_prepare_v2(db, sql.c_str(), -1, &raw, nullptr);
        sqlite::Statement stmt(raw);
        if (code != SQLITE_OK)
            return failure(code);
        int index = 0;
        for (auto item : transfer::Drain{transfer::move(values)}) {
            ++index;
            code = std::visit(
                [raw, index](auto value) {
                    using T = decltype(value);
                    if constexpr (std::is_same_v<T, std::string>)
                        return sqlite::bind_text(raw, index, value);
                    else if constexpr (std::is_same_v<T, std::int64_t>)
                        return sqlite3_bind_int64(raw, index, value);
                    else
                        return sqlite3_bind_null(raw, index);
                },
                transfer::move(item));
            if (code != SQLITE_OK)
                return failure(code);
        }
        return stmt;
    }
    std::variant<sqlite::Database, Status> open() const {
        sqlite3* raw = nullptr;
        auto code = sqlite3_open_v2(path_.c_str(), &raw,
                                    SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX, nullptr);
        sqlite::Database db(raw);
        if (code != SQLITE_OK)
            return failure(code);
        if (code = sqlite3_busy_timeout(raw, 30000); code != SQLITE_OK)
            return failure(code);
        return db;
    }
    static Reply query(sqlite3* db, std::string where, Params params) {
        auto prepared =
            prepare(db,
                    std::string("SELECT ") + columns + " FROM channel_endpoints " + where +
                        " ORDER BY channel_kind COLLATE BINARY,endpoint_id COLLATE BINARY",
                    transfer::move(params));
        if (auto* error = std::get_if<Status>(&prepared))
            return {*error};
        return Cursor{std::get<sqlite::Statement>(transfer::move(prepared))}.collect();
    }
    // The cursor owns its statement. Each row owns its columns before the next step.
    struct Cursor {
        sqlite::Statement stmt;
        Reply collect() {
            Reply result;
            int code;
            for (;;) {
                code = sqlite3_step(stmt.get());
                if (code != SQLITE_ROW)
                    break;
                auto row = read(stmt.get());
                if (!row)
                    return {{Code::invalid}};
                result.rows.push_back(transfer::move(row).value());
            }
            if (code != SQLITE_DONE)
                return {failure(code)};
            return result;
        }
    };
    static Reply lookup(sqlite3* db, std::string id) {
        auto got = query(db, "WHERE endpoint_id=?1", {transfer::move(id)});
        if (got.rows.size() > 1)
            return {{Code::invalid}};
        return got;
    }
    static Reply rollback(sqlite3* db, Reply result, bool commit) {
        if (sqlite3_get_autocommit(db)) {
            result.status.extent = commit ? Extent::unknown : Extent::rolled_back;
            return result;
        }
        auto code = sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        if (code == SQLITE_OK)
            result.status.extent = Extent::rolled_back;
        else {
            result.status.cleanup = code;
            result.status.extent = Extent::unknown;
        }
        return result;
    }
    template <class Work, class... Args>
    static Reply transaction(sqlite3* db, Work work, Args... args) {
        auto code = sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
        if (code != SQLITE_OK)
            return {failure(code)};
        auto result = work(transfer::move(args)...);
        if (!result.status.ok())
            return rollback(db, transfer::move(result), false);
        code = sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
        if (code != SQLITE_OK)
            return rollback(db, {failure(code)}, true);
        result.status.extent = Extent::committed;
        return result;
    }
    static Reply save(sqlite3* db, Row value) {
        auto id = value.id;
        auto prepared = prepare(
            db,
            std::string("INSERT INTO channel_endpoints(") + columns +
                ") VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16) "
                "ON CONFLICT(endpoint_id) DO UPDATE SET channel_kind=excluded.channel_kind,binding_key=excluded.binding_key,enabled=excluded.enabled,"
                "max_message_chars=excluded.max_message_chars,preferred_parse_mode=excluded.preferred_parse_mode,segment_by_default=excluded.segment_by_default,"
                "preserve_code_blocks=excluded.preserve_code_blocks,supports_typing=excluded.supports_typing,supports_receipt_marker=excluded.supports_receipt_marker,"
                "supports_message_edit=excluded.supports_message_edit,binding_metadata=excluded.binding_metadata,send_policy_blob=excluded.send_policy_blob,"
                "updated_at=excluded.updated_at,detached_at=excluded.detached_at",
            {std::exchange(value.id, {}), std::exchange(value.kind, {}),
             std::exchange(value.binding, {}), std::int64_t(value.enabled),
             optional(value.max_chars), optional(std::exchange(value.parse_mode, {})),
             std::int64_t(value.segment), std::int64_t(value.preserve), std::int64_t(value.typing),
             std::int64_t(value.receipt), std::int64_t(value.edit),
             std::exchange(value.metadata, {}), std::exchange(value.policy, {}),
             std::exchange(value.created, {}), std::exchange(value.updated, {}),
             optional(std::exchange(value.detached, {}))});
        if (auto* error = std::get_if<Status>(&prepared))
            return {*error};
        auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
        auto code = sqlite3_step(stmt.get());
        if (code != SQLITE_DONE)
            return {failure(code)};
        stmt.reset();
        auto result = lookup(db, transfer::move(id));
        if (result.status.ok() && result.rows.size() != 1)
            return {{Code::invalid}};
        return result;
    }
    static void patch(Row* row, Patch value) {
        if (value.kind)
            row->kind.assign(std::exchange(*value.kind, {}));
        if (value.binding)
            row->binding.assign(std::exchange(*value.binding, {}));
        if (value.enabled)
            row->enabled = *value.enabled;
        if (value.max_chars) {
            if (*value.max_chars)
                row->max_chars.emplace(**value.max_chars);
            else
                row->max_chars.reset();
        }
        if (value.parse_mode) {
            if (*value.parse_mode)
                row->parse_mode.emplace(std::exchange(**value.parse_mode, {}));
            else
                row->parse_mode.reset();
        }
        if (value.segment)
            row->segment = *value.segment;
        if (value.preserve)
            row->preserve = *value.preserve;
        if (value.typing)
            row->typing = *value.typing;
        if (value.receipt)
            row->receipt = *value.receipt;
        if (value.edit)
            row->edit = *value.edit;
        if (value.metadata)
            row->metadata.assign(std::exchange(*value.metadata, {}));
        if (value.policy)
            row->policy.assign(std::exchange(*value.policy, {}));
        if (value.detached) {
            if (*value.detached)
                row->detached.emplace(std::exchange(**value.detached, {}));
            else
                row->detached.reset();
        }
    }

    static Reply discard_endpoint(sqlite3* db, std::string stamp) {
        return save(db, Row{.id = "null",
                            .kind = "null",
                            .binding = "/dev/null",
                            .created = stamp,
                            .updated = transfer::move(stamp)});
    }

  public:
    Status configure(std::string path) {
        if (!text(path))
            return {Code::invalid};
        path_.assign(transfer::move(path));
        auto candidate = open();
        if (auto* error = std::get_if<Status>(&candidate))
            return *error;
        auto db = std::get<sqlite::Database>(transfer::move(candidate));
        auto prepared = prepare(
            db.get(), std::string("SELECT ") + columns + " FROM channel_endpoints LIMIT 0", {});
        if (auto* error = std::get_if<Status>(&prepared))
            return *error;
        return {};
    }
    // Only the declared virtual discard sink may acquire a row on first mutation.
    struct Preference {
        Status status;
        bool changed = false;
        std::optional<AuthUndo> undo{};
    };
    Preference set_auth(std::string id, std::string kind, std::string stamp, AuthChange change) {
        if (!text(id) || !text(kind) || !text(stamp))
            return {{Code::invalid}};
        auto opened = open();
        if (auto* error = std::get_if<Status>(&opened))
            return {*error};
        auto db = std::get<sqlite::Database>(transfer::move(opened));
        bool changed = false;
        std::optional<AuthUndo> undo_record;
        auto status =
            transaction(
                db.get(),
                [db = db.get(), id = transfer::move(id), kind = transfer::move(kind),
                 stamp = transfer::move(stamp), changed = &changed,
                 undo_record = &undo_record](AuthChange change) -> Reply {
                    auto existing = lookup(db, id);
                    if (!existing.status.ok())
                        return existing;
                    bool created = existing.rows.empty() && id == "null" && kind == "null" &&
                                   std::holds_alternative<AuthPatch>(change);
                    auto old = created ? discard_endpoint(db, stamp) : transfer::move(existing);
                    if (!old.status.ok())
                        return old;
                    if (old.rows.size() != 1)
                        return {{Code::invalid}};
                    auto const* row = &old.rows.front();
                    if (row->kind != kind || row->detached || !row->enabled)
                        return {{Code::invalid}};
                    std::string next;
                    if (auto* patch = std::get_if<AuthPatch>(&change)) {
                        auto merged = merge(row->metadata, std::exchange(patch->metadata, {}));
                        if (!merged)
                            return {{Code::invalid}};
                        next.assign(transfer::move(merged).value());
                        if (next == row->metadata && !created)
                            return {};
                        if (kind != "socket" && kind != "null")
                            undo_record->emplace(
                                AuthUndo{row->binding, row->metadata, next, stamp});
                    } else {
                        auto* undo = std::get_if<AuthUndo>(&change);
                        if (!undo)
                            return {{Code::invalid}};
                        if (row->metadata != undo->installed || row->updated != undo->stamp ||
                            row->binding != undo->binding || !object(undo->previous))
                            return {{Code::busy}};
                        next.assign(std::exchange(undo->previous, {}));
                    }
                    auto prepared = prepare(
                        db,
                        "UPDATE channel_endpoints SET binding_metadata=?1,updated_at=?2 WHERE endpoint_id=?3 AND channel_kind=?4",
                        {next, stamp, id, kind});
                    if (auto* error = std::get_if<Status>(&prepared))
                        return {*error};
                    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
                    auto rc = sqlite3_step(stmt.get());
                    if (rc != SQLITE_DONE)
                        return {failure(rc)};
                    if (sqlite3_changes(db) != 1)
                        return {{Code::storage, SQLITE_CONSTRAINT}};
                    stmt.reset();
                    auto read = lookup(db, id);
                    if (!read.status.ok())
                        return read;
                    if (read.rows.size() != 1)
                        return {{Code::storage, SQLITE_CONSTRAINT}};
                    auto const* after = &read.rows.front();
                    if (after->kind != kind || after->binding != row->binding ||
                        after->metadata != next || after->updated != stamp || !after->enabled ||
                        after->detached)
                        return {{Code::storage, SQLITE_CONSTRAINT}};
                    *changed = true;
                    return {};
                },
                transfer::move(change))
                .status;
        if (!status.ok())
            return {status};
        return {status, changed, transfer::move(undo_record)};
    }
    Preference set_preference(std::string id, std::string kind, std::string stamp, bool acceptance,
                              bool value) {
        if (!text(id) || !text(kind) || !text(stamp))
            return {{Code::invalid}};
        auto opened = open();
        if (auto* error = std::get_if<Status>(&opened))
            return {*error};
        auto db = std::get<sqlite::Database>(transfer::move(opened));
        bool changed = false;
        auto status =
            transaction(
                db.get(),
                [db = db.get(), id = transfer::move(id), kind = transfer::move(kind),
                 stamp = transfer::move(stamp), value, acceptance, changed = &changed]() -> Reply {
                    auto existing = lookup(db, id);
                    if (!existing.status.ok())
                        return existing;
                    bool create = existing.rows.empty() && id == "null" && kind == "null";
                    if (create && value)
                        return {};
                    auto old = create ? discard_endpoint(db, stamp) : transfer::move(existing);
                    if (!old.status.ok())
                        return old;
                    if (old.rows.size() != 1 || old.rows[0].kind != kind)
                        return {{Code::invalid}};
                    *changed = acceptance ? old.rows[0].enabled != value
                                          : old.rows[0].detached.has_value() == value;
                    if (!*changed)
                        return {};
                    auto sql =
                        acceptance
                            ? "UPDATE channel_endpoints SET enabled=?1,updated_at=?2 WHERE endpoint_id=?3 AND channel_kind=?4"
                            : "UPDATE channel_endpoints SET detached_at=CASE WHEN ?1 THEN NULL ELSE ?2 END,updated_at=?2 WHERE endpoint_id=?3 AND channel_kind=?4";
                    auto prepared = prepare(db, sql, {std::int64_t(value), stamp, id, kind});
                    if (auto* error = std::get_if<Status>(&prepared))
                        return {*error};
                    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
                    auto rc = sqlite3_step(stmt.get());
                    if (rc != SQLITE_DONE)
                        return {failure(rc)};
                    if (sqlite3_changes(db) != 1)
                        return {{Code::storage, SQLITE_CONSTRAINT}};
                    stmt.reset();
                    auto read = lookup(db, id);
                    if (!read.status.ok())
                        return read;
                    if (read.rows.size() != 1)
                        return {{Code::invalid}};
                    auto const* row = &read.rows.front();
                    if (row->kind != kind || row->binding != old.rows.front().binding ||
                        row->updated != stamp ||
                        (acceptance
                             ? row->enabled != value || row->detached != old.rows.front().detached
                             : row->enabled != old.rows.front().enabled ||
                                   row->detached.has_value() == value))
                        return {{Code::storage, SQLITE_CONSTRAINT}};
                    return {};
                })
                .status;
        return {status, changed && status.ok()};
    }
    Reply apply(Command command) {
        auto candidate = open();
        if (auto* error = std::get_if<Status>(&candidate))
            return {*error};
        return Connection{std::get<sqlite::Database>(transfer::move(candidate))}.dispatch(
            transfer::move(command));
    }

  private:
    struct Connection {
        sqlite::Database db;
        Reply dispatch(Command command) {
            auto* raw = db.get();
            return std::visit(
                [raw](auto value) -> Reply {
                    using T = decltype(value);
                    if constexpr (std::is_same_v<T, List>) {
                        if (value.kind && !value.kind->empty())
                            return query(raw,
                                         value.enabled_only ? "WHERE enabled=1 AND channel_kind=?1"
                                                            : "WHERE channel_kind=?1",
                                         {std::exchange(*value.kind, {})});
                        return query(raw, value.enabled_only ? "WHERE enabled=1" : "", {});
                    } else if constexpr (std::is_same_v<T, Find>) {
                        if (!text(value.kind) || !text(value.binding, false))
                            return {{Code::invalid}};
                        auto result = query(
                            raw, "WHERE channel_kind=?1 AND binding_key=?2",
                            {std::exchange(value.kind, {}), std::exchange(value.binding, {})});
                        if (result.status.ok() && result.rows.size() > 1)
                            return {{Code::invalid}};
                        return result;
                    } else {
                        if (!text(value.id))
                            return {{Code::invalid}};
                        if constexpr (std::is_same_v<T, Get>)
                            return lookup(raw, std::exchange(value.id, {}));
                        else {
                            if (!text(value.timestamp))
                                return {{Code::invalid}};
                            return transaction(
                                raw,
                                [raw](auto value) -> Reply {
                                    auto got = lookup(raw, value.id);
                                    if (!got.status.ok())
                                        return got;
                                    if (got.rows.empty() && !std::is_same_v<T, Patch>)
                                        return {};
                                    Row row = got.rows.empty()
                                                  ? Row{}
                                                  : std::exchange(got.rows.front(), {});
                                    if (got.rows.empty()) {
                                        row.id.assign(value.id);
                                        row.created.assign(value.timestamp);
                                    }
                                    row.updated.assign(value.timestamp);
                                    if constexpr (std::is_same_v<T, Patch>) {
                                        if (got.rows.empty() && (!value.kind || !value.binding))
                                            return {{Code::invalid}};
                                        patch(&row, std::exchange(value, {}));
                                    } else if constexpr (std::is_same_v<T, Enabled>)
                                        row.enabled = value.value;
                                    else if constexpr (std::is_same_v<T, Attached>) {
                                        if (value.detached)
                                            row.detached.emplace(
                                                std::exchange(*value.detached, {}));
                                        else
                                            row.detached.reset();
                                    } else {
                                        auto combined =
                                            merge(row.metadata, std::exchange(value.metadata, {}));
                                        if (!combined)
                                            return {{Code::invalid}};
                                        row.metadata.assign(transfer::move(combined).value());
                                    }
                                    if (!text(row.kind) || !text(row.binding, false) ||
                                        !object(row.metadata) || !object(row.policy))
                                        return {{Code::invalid}};
                                    return save(raw, transfer::move(row));
                                },
                                transfer::move(value));
                        }
                    }
                },
                transfer::move(command));
        }
    };
};
}
