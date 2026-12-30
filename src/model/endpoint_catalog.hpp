#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/transfer.hpp"
#include "pal_native/endpoint_catalog_values.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include <utility>
#include <map>
#include <limits>

namespace pal::native_v1::model::endpoints {
namespace catalog_detail {
// SQL projection and the typed row decoder use the same ordered contract.
// The trailing constant permits every generated column to have a comma.
inline constexpr char select_all[] = "SELECT "
#define PAL_ENDPOINT_TEXT(field) #field ","
#define PAL_ENDPOINT_OPTIONAL_TEXT(field) #field ","
#define PAL_ENDPOINT_OPTIONAL_INT(field) #field ","
#define PAL_ENDPOINT_INT(field) #field ","
#define PAL_ENDPOINT_BOOL(field) #field ","
#define PAL_ENDPOINT_JSON(field) #field ","
#include "pal_native/endpoint_catalog_fields.def"
#undef PAL_ENDPOINT_TEXT
#undef PAL_ENDPOINT_OPTIONAL_TEXT
#undef PAL_ENDPOINT_OPTIONAL_INT
#undef PAL_ENDPOINT_INT
#undef PAL_ENDPOINT_BOOL
#undef PAL_ENDPOINT_JSON
                                     "1 FROM llm_endpoints";
inline Inventory failure(int code) {
    auto primary = code & 0xff;
    return {primary == SQLITE_BUSY || primary == SQLITE_LOCKED ? settings::Code::busy
                                                               : settings::Code::storage,
            code, "native endpoint catalogue database read failed"};
}
inline bool read_field(sqlite3_stmt* stmt, int column, std::string* target) {
    auto value = sqlite::column_text(stmt, column);
    if (!value.valid || !value.value)
        return false;
    target->assign(std::exchange(*value.value, {}));
    return true;
}
inline bool read_field(sqlite3_stmt* stmt, int column, std::optional<std::string>* target) {
    auto value = sqlite::column_text(stmt, column);
    if (!value.valid)
        return false;
    if (value.value)
        target->emplace(*transfer::move(value).value);
    else
        target->reset();
    return true;
}
inline bool read_field(sqlite3_stmt* stmt, int column, std::int64_t* target) {
    if (sqlite3_column_type(stmt, column) != SQLITE_INTEGER)
        return false;
    *target = sqlite3_column_int64(stmt, column);
    return true;
}
inline bool read_field(sqlite3_stmt* stmt, int column, std::optional<std::int64_t>* target) {
    if (sqlite3_column_type(stmt, column) == SQLITE_NULL)
        return true;
    std::int64_t value{};
    if (!read_field(stmt, column, &value))
        return false;
    target->emplace(value);
    return true;
}
inline bool read_field(sqlite3_stmt* stmt, int column, bool* target) {
    std::int64_t value{};
    if (!read_field(stmt, column, &value))
        return false;
    *target = value != 0;
    return true;
}
}
inline Inventory read_catalog(sqlite3* database, Query query, std::optional<std::string> identity) {
    if (!database)
        return {settings::Code::unavailable, 0, "native endpoint catalogue not configured"};
    auto sql = std::string(catalog_detail::select_all);
    if (query.enabled_only)
        sql += " WHERE enabled=1";
    if (identity)
        sql += query.enabled_only ? " AND endpoint_id=?" : " WHERE endpoint_id=?";
    sql += " ORDER BY priority, endpoint_id";
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(database, sql.c_str(), -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK)
        return catalog_detail::failure(sqlite3_extended_errcode(database));
    if (identity) {
        if (code = sqlite::bind_text(statement.get(), 1, *identity); code != SQLITE_OK)
            return catalog_detail::failure(code);
    }

    Inventory result;
    for (;;) {
        code = sqlite3_step(statement.get());
        if (code != SQLITE_ROW)
            break;
        Row row;
        int column = 0;
#define PAL_ENDPOINT_FIELD(field)                                                                  \
    if (!catalog_detail::read_field(statement.get(), column++, &row.field))                        \
        return {settings::Code::invalid, 0, "invalid native endpoint column: " #field};
#define PAL_ENDPOINT_TEXT(field) PAL_ENDPOINT_FIELD(field)
#define PAL_ENDPOINT_OPTIONAL_TEXT(field) PAL_ENDPOINT_FIELD(field)
#define PAL_ENDPOINT_OPTIONAL_INT(field) PAL_ENDPOINT_FIELD(field)
#define PAL_ENDPOINT_INT(field) PAL_ENDPOINT_FIELD(field)
#define PAL_ENDPOINT_BOOL(field) PAL_ENDPOINT_FIELD(field)
#define PAL_ENDPOINT_JSON(field) PAL_ENDPOINT_FIELD(field)
#include "pal_native/endpoint_catalog_fields.def"
#undef PAL_ENDPOINT_FIELD
#undef PAL_ENDPOINT_TEXT
#undef PAL_ENDPOINT_OPTIONAL_TEXT
#undef PAL_ENDPOINT_OPTIONAL_INT
#undef PAL_ENDPOINT_INT
#undef PAL_ENDPOINT_BOOL
#undef PAL_ENDPOINT_JSON
        if (column + 1 != sqlite3_column_count(statement.get()))
            return {settings::Code::invalid, 0, "native endpoint projection size changed"};
        result.rows.push_back(transfer::move(row));
    }
    if (code != SQLITE_DONE)
        return catalog_detail::failure(sqlite3_extended_errcode(database));
    return result;
}
inline Inventory read_catalog(sqlite3* database, Query query) {
    return read_catalog(database, transfer::move(query), std::nullopt);
}

// The owner retains one bounded raw catalogue inventory. Only exact
// row equality can authorize reuse; a revision is not a content hash.
class RevisionCatalog {
    struct Cached {
        std::uint64_t token{};
        Row row;
    };
    using Cache = std::map<std::string, Cached, std::less<>>;
    std::optional<Cache> cached_;
    std::optional<std::uint64_t> revision_of(Row const* row) const {
        if (!cached_)
            return {};
        auto found = cached_->find(row->endpoint_id);
        if (found == cached_->end() || !found->second.row.matches(row))
            return {};
        return found->second.token;
    }
    std::uint64_t next_token_ = 1;
    static constexpr std::size_t cache_budget = 4ull * 1024 * 1024;
    static std::optional<std::size_t> row_cost(Row const* row, std::size_t available) {
        auto remaining = available;
        auto charge = [balance = &remaining](std::size_t n) {
            if (n > *balance)
                return false;
            *balance -= n;
            return true;
        };
        if (!charge(sizeof(Cached) + sizeof(std::string)) || !charge(row->endpoint_id.size()))
            return {};
#define PAL_ENDPOINT_TEXT(field)                                                                   \
    if (!charge(row->field.size()))                                                                \
        return {};
#define PAL_ENDPOINT_OPTIONAL_TEXT(field)                                                          \
    if (row->field && !charge(row->field->size()))                                                 \
        return {};
#define PAL_ENDPOINT_OPTIONAL_INT(field)
#define PAL_ENDPOINT_INT(field)
#define PAL_ENDPOINT_BOOL(field)
#define PAL_ENDPOINT_JSON(field) PAL_ENDPOINT_TEXT(field)
#include "pal_native/endpoint_catalog_fields.def"
#undef PAL_ENDPOINT_TEXT
#undef PAL_ENDPOINT_OPTIONAL_TEXT
#undef PAL_ENDPOINT_OPTIONAL_INT
#undef PAL_ENDPOINT_INT
#undef PAL_ENDPOINT_BOOL
#undef PAL_ENDPOINT_JSON
        return available - remaining;
    }

  public:
    RevisionInventory read(sqlite3* database, RevisionQuery query) {
        std::map<std::string, std::uint64_t, std::less<>> known;
        for (auto key = query.known.begin(); key != query.known.end(); ++key)
            if (!key->token ||
                !known.emplace(std::exchange(key->endpoint_id, {}), key->token).second)
                return {settings::Code::invalid, 0, "invalid native endpoint catalogue cursor"};
        auto read = read_catalog(database, {query.enabled_only});
        if (!read)
            return {read.code, read.sqlite_code, std::exchange(read.diagnostic, {})};
        RevisionInventory result;
        result.rows.reserve(read.rows.size());
        Cache next;
        auto token = next_token_;
        auto remaining = cache_budget;
        for (auto row : transfer::Drain{transfer::move(read).rows}) {
            auto identity = row.endpoint_id;
            auto old = revision_of(&row);
            auto prior = known.find(identity);

            std::uint64_t revision{};
            if (old)
                revision = *old;
            else {
                if (!token || token == std::numeric_limits<std::uint64_t>::max())
                    return {settings::Code::invalid, 0,
                            "native endpoint catalogue revision exhausted"};
                revision = token++;
            }
            bool reuse = old && prior != known.end() && prior->second == revision;
            // The complete detached inventory is returned in SQLite order. Raw
            // JSON columns cross Portal only for an unacknowledged exact revision.
            auto cost = row_cost(&row, remaining);
            if (cost) {
                remaining -= *cost;
                result.rows.push_back(
                    {{identity, revision}, reuse ? std::nullopt : std::optional<Row>(row)});
                if (!next.emplace(transfer::move(identity), Cached{revision, transfer::move(row)})
                         .second)
                    return {settings::Code::invalid, 0,
                            "duplicate native endpoint catalogue identity"};
            } else {
                result.rows.push_back(
                    {{transfer::move(identity), revision},
                     reuse ? std::nullopt : std::optional<Row>(transfer::move(row))});
            }
        }
        cached_.emplace(transfer::move(next));
        next_token_ = token;
        return result;
    }
};

}
