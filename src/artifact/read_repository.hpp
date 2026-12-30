#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include <array>
#include <cstdint>
#include <variant>
#include <vector>

namespace pal::native_v1::artifact::read_repository {
inline constexpr unsigned contract_version = 1;
enum class Code : unsigned { ok, invalid, storage, schema };
enum class Query : unsigned {
    record,
    records,
    pending_cleanup,
    missing_hot,
    representation,
    representations,
    hot,
    hot_states,
    expired,
    counts
};
using Field = std::variant<std::string, std::int64_t>;
using Row = std::vector<Field>;
struct Receipt {
    Code code = Code::ok;
    int system = SQLITE_OK;
    std::vector<Row> rows{};
};
inline constexpr char record_columns[] =
    "artifact_id,scope_key,turn_id,kind,source_channel,file_name,original_path,original_mime_type,original_size_bytes,"
    "normalized_path,normalized_mime_type,normalized_size_bytes,summary,status,notes,metadata_blob,created_at,updated_at";
inline constexpr char representation_columns[] =
    "representation_id,artifact_id,representation_kind,selector_blob,path,mime_type,size_bytes,text_preview,summary,status,metadata_blob,created_at,updated_at";
inline constexpr char hot_columns[] =
    "hot_id,artifact_id,scope_key,last_accessed_at,expires_at,hard_expires_at,access_count";
struct Select {
    std::string sql;
    std::vector<std::string> parameters;
    std::vector<std::uint8_t> integers;
};
inline Select selection(Query query, std::string a, std::string b) {
    Select value;
    auto add = [out = &value](std::string predicate, std::string field) {
        out->sql += out->parameters.empty() && out->sql.find(" WHERE ") == std::string::npos
                        ? " WHERE "
                        : " AND ";
        out->sql += predicate;
        out->parameters.emplace_back(transfer::move(field));
    };
    switch (query) {
    case Query::record:
    case Query::records:
    case Query::pending_cleanup:
    case Query::missing_hot:
        value.sql.assign(std::string("SELECT ") + record_columns + " FROM artifact_records");
        value.integers.resize(18);
        value.integers[11] = true;
        value.integers[8] = true;
        if (query == Query::record)
            add("artifact_id=?", transfer::move(a));
        else {
            if (query == Query::pending_cleanup)
                value.sql += " WHERE status='retiring'";
            if (query == Query::missing_hot)
                value.sql +=
                    " WHERE status NOT IN ('retiring','retired') AND NOT EXISTS (SELECT 1 FROM artifact_hot_states AS h WHERE h.artifact_id=artifact_records.artifact_id AND h.scope_key=artifact_records.scope_key)";
            if (!a.empty())
                add("scope_key=?", transfer::move(a));
            if (query == Query::records && !b.empty())
                add("turn_id=?", transfer::move(b));
            if (query == Query::records)
                value.sql += " ORDER BY created_at DESC,artifact_id";
        }
        break;
    case Query::representation:
    case Query::representations:
        value.sql.assign(std::string("SELECT ") + representation_columns +
                         " FROM artifact_representations");
        value.integers.resize(13);
        value.integers[6] = true;
        add(query == Query::representation ? "representation_id=?" : "artifact_id=?",
            transfer::move(a));
        if (query == Query::representations) {
            if (!b.empty())
                add("representation_kind=?", transfer::move(b));
            value.sql += " ORDER BY representation_kind,representation_id";
        }
        break;
    case Query::hot:
    case Query::hot_states:
    case Query::expired:
        value.sql.assign(std::string("SELECT ") + hot_columns + " FROM artifact_hot_states");
        value.integers.resize(7);
        value.integers[6] = true;
        if (query == Query::hot)
            add("hot_id=?", transfer::move(a));
        else {
            if (query == Query::expired)
                add("expires_at<=?", transfer::move(b));
            if (!a.empty())
                add("scope_key=?", transfer::move(a));
            if (query == Query::hot_states)
                value.sql += " ORDER BY last_accessed_at DESC,artifact_id";
        }
        break;
    case Query::counts:
        // One SQLite statement means both counts observe one snapshot.
        value.sql.assign(
            "SELECT status,count(*),0 FROM artifact_records WHERE scope_key=? GROUP BY status "
            "UNION ALL SELECT '',count(*),1 FROM artifact_hot_states WHERE scope_key=?");
        value.parameters.assign(2, a);
        value.integers.assign({false, true, true});
        break;
    }
    return value;
}
class WriteOwner;
class Owner final {
    friend class WriteOwner;
    std::string path_;
    Receipt ready_{Code::invalid};
    using Connection = std::variant<sqlite::Database, Receipt>;
    Connection open() const {
        sqlite3* raw = nullptr;
        auto code = sqlite3_open_v2(path_.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
        sqlite::Database db(raw);
        if (code != SQLITE_OK)
            return Receipt{Code::storage, code};
        if (code = sqlite3_busy_timeout(raw, 5000); code != SQLITE_OK)
            return Receipt{Code::storage, code};
        if (code = sqlite3_exec(raw, "PRAGMA query_only=ON", nullptr, nullptr, nullptr);
            code != SQLITE_OK)
            return Receipt{Code::storage, code};
        return db;
    }
    static Receipt read(sqlite3* db, Select value, bool inventory) {
        sqlite3_stmt* raw = nullptr;
        if (inventory)
            value.sql += " LIMIT 0";
        auto code = sqlite3_prepare_v2(db, value.sql.c_str(), -1, &raw, nullptr);
        sqlite::Statement statement(raw);
        if (code != SQLITE_OK)
            return {Code::schema, code};
        for (std::size_t i = 0; i < value.parameters.size(); ++i)
            if (code = sqlite::bind_text(raw, static_cast<int>(i + 1), value.parameters[i]);
                code != SQLITE_OK)
                return {Code::storage, code};
        if (static_cast<std::size_t>(sqlite3_column_count(raw)) != value.integers.size())
            return {Code::schema, SQLITE_MISMATCH};
        Receipt result;
        for (;;) {
            code = sqlite3_step(raw);
            if (code != SQLITE_ROW)
                break;
            Row row;
            row.reserve(value.integers.size());
            for (std::size_t i = 0; i < value.integers.size(); ++i) {
                auto column = static_cast<int>(i);
                if (value.integers[i]) {
                    if (sqlite3_column_type(raw, column) != SQLITE_INTEGER)
                        return {Code::schema, SQLITE_MISMATCH};
                    row.emplace_back(static_cast<std::int64_t>(sqlite3_column_int64(raw, column)));
                } else {
                    auto text = sqlite::column_text(raw, column);
                    if (!text.valid || !text.value)
                        return {Code::schema, SQLITE_MISMATCH};
                    row.emplace_back(std::exchange(*text.value, {}));
                }
            }
            result.rows.emplace_back(transfer::move(row));
        }
        if (code != SQLITE_DONE)
            return {Code::storage, code};
        if (code = sqlite3_finalize(statement.release()); code != SQLITE_OK)
            return {Code::storage, code};
        return result;
    }
    static Receipt read(sqlite3* db, Select value) {
        return read(db, transfer::move(value), false);
    }

    Receipt check(unsigned version) const {
        if (version != contract_version || path_.empty() || path_.find('\0') != path_.npos)
            return {Code::invalid};
        auto opened = open();
        if (std::holds_alternative<Receipt>(opened))
            return std::get<Receipt>(transfer::move(opened));
        auto* db = &std::get<sqlite::Database>(opened);
        for (auto query : {Query::records, Query::representations, Query::hot_states}) {
            auto result = read(db->get(), selection(query, "", ""), true);
            if (result.code != Code::ok)
                return result;
        }
        return {};
    }

  public:
    explicit Owner(unsigned version, std::string path)
        : path_(transfer::move(path)), ready_(check(version)) {}
    Receipt status() const {
        return ready_;
    }
    Receipt query(unsigned operation, std::string a, std::string b) const {
        if (ready_.code != Code::ok)
            return ready_;
        if (operation > static_cast<unsigned>(Query::counts))
            return {Code::invalid};
        auto opened = open();
        if (std::holds_alternative<Receipt>(opened))
            return std::get<Receipt>(transfer::move(opened));
        return read(std::get<sqlite::Database>(opened).get(),
                    selection(static_cast<Query>(operation), transfer::move(a), transfer::move(b)));
    }
};
}
