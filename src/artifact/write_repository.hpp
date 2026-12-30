#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "read_repository.hpp"
#include "pal_native/json_tokens.hpp"
#include "pal_native/text_trim.hpp"
#define SM_DEF "retirement_phase.inc"
#include "jacquard/machine.hpp"
#include <type_traits>

namespace pal::native_v1::artifact::read_repository {
inline constexpr unsigned write_contract_version = 2;
enum class WriteQuery : unsigned {
    record,
    representation,
    hot,
    migrate_cleanup,
    delete_representations,
    delete_hot,
    prepare_retirement,
    retain_retirement,
    complete_retirement
};
enum class Extent : unsigned { not_applied, committed, rolled_back, unknown };
struct Mutation {
    Row fields;
};
struct WriteReceipt {
    Code code = Code::ok;
    int system = SQLITE_OK, cleanup = SQLITE_OK;
    Extent extent = Extent::not_applied;
    std::int64_t count{};
    std::vector<Row> rows{};
};
inline bool object_field(std::string_view value) {
    auto parsed = ir::split_json_object_strict(value);
    return std::holds_alternative<ir::JsonObjectMembers>(parsed);
}
using RetirementPhase = jacquard::ArtifactRetirementPhase;
inline constexpr bool retirement_step(RetirementPhase::State from, RetirementPhase::Event event,
                                      RetirementPhase::State to) noexcept {
    for (auto edge : RetirementPhase::Tab::kEdges)
        if (edge.from == from && edge.event == event && edge.to == to)
            return true;
    return false;
}
inline std::optional<std::string> metadata_text(ir::JsonObjectMembers const* fields,
                                                std::string_view key) {
    for (auto field = (*fields).cbegin(); field != (*fields).cend(); ++field) {
        if (field->key != key)
            continue;
        auto parsed = ir::parse_json(field->value);
        auto* value = std::get_if<ir::Json>(&parsed);
        if (!value)
            return {};
        if (value->is_string())
            return value->get<std::string>();
        if (value->is_null() || (value->is_boolean() && !value->get<bool>()) ||
            (value->is_number() && *value == 0) ||
            ((value->is_object() || value->is_array()) && value->empty()))
            return std::string{};
        // Internal retirement custody fields are typed strings.
        return {};
    }
    return std::string{};
}
class WriteOwner final {
    std::string path_;
    WriteReceipt ready_{Code::invalid};
    using Connection = std::variant<sqlite::Database, WriteReceipt>;
    Connection open() const {
        sqlite3* raw = nullptr;
        auto code = sqlite3_open_v2(path_.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
        sqlite::Database db(raw);
        if (code != SQLITE_OK)
            return WriteReceipt{Code::storage, code};
        if (code = sqlite3_busy_timeout(raw, 5000); code != SQLITE_OK)
            return WriteReceipt{Code::storage, code};
        if (code = sqlite3_exec(raw, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
            code != SQLITE_OK)
            return WriteReceipt{Code::storage, code};
        return db;
    }
    static WriteReceipt rollback(sqlite3* db, WriteReceipt result, bool committing) {
        if (sqlite3_get_autocommit(db)) {
            result.extent = committing ? Extent::unknown : Extent::rolled_back;
            return result;
        }
        result.cleanup = sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        result.extent = result.cleanup == SQLITE_OK ? Extent::rolled_back : Extent::unknown;
        return result;
    }
    static WriteReceipt execute(sqlite3* db, std::string sql, Row fields) {
        sqlite3_stmt* raw = nullptr;
        auto code = sqlite3_prepare_v2(db, sql.c_str(), -1, &raw, nullptr);
        sqlite::Statement stmt(raw);
        if (code != SQLITE_OK)
            return {Code::storage, code};
        if (static_cast<std::size_t>(sqlite3_bind_parameter_count(raw)) != fields.size())
            return {Code::invalid};
        for (std::size_t i = 0; i < fields.size(); ++i) {
            const auto slot = static_cast<int>(i + 1);
            if (auto* text = std::get_if<std::string>(&fields[i]))
                code = sqlite::bind_text(raw, slot, *text);
            else
                code = sqlite3_bind_int64(raw, slot, std::get<std::int64_t>(fields[i]));
            if (code != SQLITE_OK)
                return {Code::storage, code};
        }
        if (code = sqlite3_step(raw); code != SQLITE_DONE)
            return {Code::storage, code};
        auto count = sqlite3_changes64(db);
        if (code = sqlite3_finalize(stmt.release()); code != SQLITE_OK)
            return {Code::storage, code};
        return {Code::ok, SQLITE_OK, SQLITE_OK, Extent::not_applied, count};
    }
    static Query lookup_query(WriteQuery op) noexcept {
        return op == WriteQuery::record           ? Query::record
               : op == WriteQuery::representation ? Query::representation
                                                  : Query::hot;
    }
    static WriteReceipt from_read(Receipt value) {
        return {value.code, value.system,
                SQLITE_OK,  Extent::not_applied,
                0,          std::exchange(value.rows, {})};
    }
    static bool valid(WriteQuery op, Mutation const* data, std::string_view timestamp) {
        auto const* fields = &data->fields;
        if (op == WriteQuery::migrate_cleanup)
            return fields->empty();
        if (op == WriteQuery::prepare_retirement)
            return fields->size() == 3 && std::holds_alternative<std::string>((*fields)[0]) &&
                   std::holds_alternative<std::string>((*fields)[1]) &&
                   std::holds_alternative<std::string>((*fields)[2]) &&
                   !std::get<std::string>((*fields)[0]).empty() &&
                   !std::get<std::string>((*fields)[2]).empty() && !timestamp.empty();
        if (op == WriteQuery::retain_retirement || op == WriteQuery::complete_retirement) {
            if (fields->size() != (op == WriteQuery::retain_retirement ? 19 : 18) ||
                timestamp.empty())
                return false;
            auto selected = selection(Query::record, "", "");
            for (std::size_t i = 0; i < 18; ++i)
                if (selected.integers[i] != std::holds_alternative<std::int64_t>((*fields)[i]))
                    return false;
            return op != WriteQuery::retain_retirement ||
                   std::holds_alternative<std::string>((*fields)[18]);
        }

        if (op == WriteQuery::delete_representations || op == WriteQuery::delete_hot)
            return fields->size() == 1 && std::holds_alternative<std::string>((*fields)[0]);
        auto selected = selection(lookup_query(op), "", "");
        if (fields->size() != selected.integers.size())
            return false;
        for (std::size_t i = 0; i < fields->size(); ++i)
            if (selected.integers[i] != std::holds_alternative<std::int64_t>((*fields)[i]))
                return false;
        if (op == WriteQuery::record && !object_field(std::get<std::string>((*fields)[15])))
            return false;
        if (op == WriteQuery::representation &&
            (!object_field(std::get<std::string>((*fields)[3])) ||
             !object_field(std::get<std::string>((*fields)[10]))))
            return false;
        return op == WriteQuery::hot || !timestamp.empty();
    }
    static WriteReceipt upsert(sqlite3* db, WriteQuery op, Mutation value, std::string timestamp) {
        auto id = std::get<std::string>(value.fields[0]);
        auto kind = lookup_query(op);
        if (op != WriteQuery::hot) {
            const std::size_t created = op == WriteQuery::record ? 16 : 11;
            const std::size_t updated = created + 1;
            if (std::get<std::string>(value.fields[created]).empty()) {
                auto existing = Owner::read(db, selection(kind, id, ""));
                if (existing.code != Code::ok)
                    return from_read(transfer::move(existing));
                if (existing.rows.size() > 1)
                    return {Code::schema, SQLITE_CONSTRAINT};
                value.fields[created].emplace<std::string>(
                    existing.rows.empty()
                        ? timestamp
                        : std::exchange(std::get<std::string>(existing.rows.front()[created]), {}));
            }
            if (std::get<std::string>(value.fields[updated]).empty())
                value.fields[updated].emplace<std::string>(transfer::move(timestamp));
        }
        std::string sql = "INSERT OR REPLACE INTO ";
        if (op == WriteQuery::record)
            sql += std::string("artifact_records(") + record_columns + ")";
        else if (op == WriteQuery::representation)
            sql += std::string("artifact_representations(") + representation_columns + ")";
        else
            sql += std::string("artifact_hot_states(") + hot_columns + ")";
        sql += " VALUES(";
        for (std::size_t i = 0; i < value.fields.size(); ++i)
            sql += (i ? ",?" : "?");
        sql += ")";
        auto result = execute(db, transfer::move(sql), transfer::move(value).fields);
        if (result.code != Code::ok)
            return result;
        auto observed = Owner::read(db, selection(kind, transfer::move(id), ""));
        if (observed.code != Code::ok)
            return from_read(transfer::move(observed));
        if (observed.rows.size() != 1)
            return {Code::schema, SQLITE_CONSTRAINT};
        return {result.code,   result.system, result.cleanup,
                result.extent, result.count,  transfer::move(observed).rows};
    }

    // A published pending row is the exact durable receipt for the existing
    // facade's physical cleanup. No native file deletion is performed here.
    static WriteReceipt prepare_retirement(sqlite3* db, Mutation value, std::string timestamp) {
        using S = RetirementPhase::State;
        using E = RetirementPhase::Event;
        if (!retirement_step(S::Start, E::Publish, S::Pending))
            return {Code::invalid};
        auto id = std::get<std::string>(value.fields[0]);
        auto observed = Owner::read(db, selection(Query::record, id, ""));
        if (observed.code != Code::ok)
            return from_read(transfer::move(observed));
        if (observed.rows.empty()) {
            auto deleted = execute(db, "DELETE FROM artifact_hot_states WHERE artifact_id=?", {id});
            deleted.count = 0;
            return deleted;
        }
        if (observed.rows.size() != 1)
            return {Code::schema, SQLITE_CONSTRAINT};
        auto row = std::exchange(observed.rows.front(), {});
        if (std::get<std::string>(row[17]) == timestamp)
            return {Code::invalid};
        auto decoded = ir::split_json_object_strict(std::get<std::string>(row[15]));
        auto* fields = std::get_if<ir::JsonObjectMembers>(&decoded);
        if (!fields)
            return {Code::schema, SQLITE_MISMATCH};
        auto prior_time = metadata_text(fields, "retired_at"),
             prior_reason = metadata_text(fields, "retirement_reason"),
             root = metadata_text(fields, "_owned_source_root");
        if (!prior_time || !prior_reason || !root)
            return {Code::schema, SQLITE_MISMATCH};
        auto reason = prior_reason->empty() ? std::get<std::string>(value.fields[1])
                                            : *transfer::move(prior_reason);
        if (reason.empty())
            reason.assign("handler_retired");
        auto retired_time = prior_time->empty() ? std::get<std::string>(value.fields[2])
                                                : *transfer::move(prior_time);
        auto status = std::get<std::string>(row[13]);
        const bool first = status != "retiring" && status != "retired";
        auto owned = text::strip(*root);
        ir::Json metadata{{"retired_at", retired_time},
                          {"retirement_reason", reason},
                          {"managed_cleanup", "pending"}};
        if (!owned.empty())
            wire_json::put(&metadata, "_owned_source_root", std::string(owned));
        row[6].emplace<std::string>();
        row[8].emplace<std::int64_t>();
        row[9].emplace<std::string>();
        row[11].emplace<std::int64_t>();
        row[13].emplace<std::string>(std::string("retiring"));
        row[14].emplace<std::string>("artifact handler retired: " + reason);
        row[15].emplace<std::string>(metadata.dump());
        row[17].emplace<std::string>(transfer::move(timestamp));
        auto saved = upsert(db, WriteQuery::record, {transfer::move(row)}, "");
        if (saved.code == Code::ok)
            saved.count = first ? 1 : 0;
        return saved;
    }
    static WriteReceipt settle_retirement(sqlite3* db, WriteQuery op, Mutation value,
                                          std::string timestamp) {
        using S = RetirementPhase::State;
        using E = RetirementPhase::Event;
        const bool complete = op == WriteQuery::complete_retirement;
        if (!retirement_step(S::Pending, complete ? E::Complete : E::Retain,
                             complete ? S::Done : S::Failed))
            return {Code::invalid};
        std::string error;
        if (!complete) {
            error.assign(std::get<std::string>(value.fields.back()));
            value.fields.pop_back();
        }
        auto id = std::get<std::string>(value.fields[0]);
        auto observed = Owner::read(db, selection(Query::record, id, ""));
        if (observed.code != Code::ok)
            return from_read(transfer::move(observed));
        // No settlement against a changed/missing/different operation receipt.
        if (observed.rows.size() != 1 || observed.rows.front() != value.fields ||
            std::get<std::string>(value.fields[13]) != "retiring" ||
            std::get<std::string>(value.fields[17]) == timestamp)
            return {Code::invalid};
        auto parsed = ir::parse_json(std::get<std::string>(value.fields[15]));
        auto* metadata = std::get_if<ir::Json>(&parsed);
        if (!metadata || !metadata->is_object() || !metadata->contains("managed_cleanup") ||
            (*metadata)["managed_cleanup"] != "pending")
            return {Code::schema, SQLITE_MISMATCH};
        if (complete) {
            auto removed =
                execute(db, "DELETE FROM artifact_representations WHERE artifact_id=?", {id});
            if (removed.code != Code::ok)
                return removed;
            auto hot = execute(db, "DELETE FROM artifact_hot_states WHERE artifact_id=?", {id});
            if (hot.code != Code::ok)
                return hot;
            metadata->erase("_owned_source_root");
            metadata->erase("cleanup_error");
            wire_json::put(metadata, "managed_cleanup", "complete");
            value.fields[13].emplace<std::string>(std::string("retired"));
        } else
            wire_json::put(metadata, "cleanup_error", transfer::move(error));
        value.fields[15].emplace<std::string>(metadata->dump());
        value.fields[17].emplace<std::string>(transfer::move(timestamp));
        return upsert(db, WriteQuery::record, transfer::move(value), "");
    }

    static WriteReceipt apply(sqlite3* db, WriteQuery op, Mutation value, std::string timestamp) {
        if (op <= WriteQuery::hot)
            return upsert(db, op, transfer::move(value), transfer::move(timestamp));
        else if (op == WriteQuery::prepare_retirement)
            return prepare_retirement(db, transfer::move(value), transfer::move(timestamp));
        else if (op == WriteQuery::retain_retirement || op == WriteQuery::complete_retirement)
            return settle_retirement(db, op, transfer::move(value), transfer::move(timestamp));
        else if (op == WriteQuery::migrate_cleanup)
            return execute(
                db,
                "UPDATE artifact_records SET status='retiring' WHERE status='retired' AND COALESCE(json_extract(metadata_blob,'$.managed_cleanup'),'')!='complete'",
                {});
        else
            return execute(db,
                           op == WriteQuery::delete_representations
                               ? "DELETE FROM artifact_representations WHERE artifact_id=?"
                               : "DELETE FROM artifact_hot_states WHERE artifact_id=?",
                           transfer::move(value).fields);
    }
    WriteReceipt check(unsigned version) const {
        if (version != write_contract_version || path_.empty() || path_.find('\0') != path_.npos)
            return {Code::invalid};
        auto read_status = Owner(contract_version, path_).status();
        if (read_status.code != Code::ok)
            return from_read(transfer::move(read_status));
        auto opened = open();
        if (std::holds_alternative<WriteReceipt>(opened))
            return std::get<WriteReceipt>(transfer::move(opened));
        auto* db = &std::get<sqlite::Database>(opened);
        if (sqlite3_db_readonly(db->get(), "main") != 0)
            return {Code::storage, SQLITE_READONLY};
        return {};
    }

  public:
    explicit WriteOwner(unsigned version, std::string path)
        : path_(transfer::move(path)), ready_(check(version)) {}
    WriteReceipt status() const {
        return ready_;
    }
    WriteReceipt mutate(unsigned operation, Mutation value, std::string timestamp) const {
        if (ready_.code != Code::ok)
            return ready_;
        if (operation > static_cast<unsigned>(WriteQuery::complete_retirement))
            return {Code::invalid};
        auto op = static_cast<WriteQuery>(operation);
        if (!valid(op, &value, timestamp))
            return {Code::invalid};
        auto opened = open();
        if (std::holds_alternative<WriteReceipt>(opened))
            return std::get<WriteReceipt>(transfer::move(opened));
        auto* db = &std::get<sqlite::Database>(opened);
        auto code = sqlite3_exec(db->get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
        if (code != SQLITE_OK)
            return {Code::storage, code};
        auto result = apply(db->get(), op, transfer::move(value), transfer::move(timestamp));
        if (result.code != Code::ok)
            return rollback(db->get(), transfer::move(result), false);
        if (code = sqlite3_exec(db->get(), "COMMIT", nullptr, nullptr, nullptr); code != SQLITE_OK)
            return rollback(db->get(), {Code::storage, code}, true);
        result.extent = Extent::committed;
        return result;
    }
};
}
