#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_settings_values.hpp"
#include "endpoint_catalog.hpp"
#include "switch_evidence.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include "pal_native/text_trim.hpp"
#include "pal_native/utf8_validate.hpp"
#include <set>
#include <type_traits>
#include <utility>

namespace pal::native_v1::model::settings {
namespace detail {
using ::pal::native_v1::text::strip;
inline std::optional<std::string> normalized_active(std::optional<std::string> value) {
    if (!value)
        return {};
    auto normalized = strip(*transfer::move(value));
    return normalized.empty() ? std::nullopt
                              : std::optional<std::string>(transfer::move(normalized));
}
inline std::optional<std::string> setting_key(Key key) {
    if (key.kind == Kind::literal)
        return std::exchange(key.endpoint, {});
    if (key.kind == Kind::active)
        return key.endpoint.empty() ? std::optional<std::string>("active_llm_endpoint_id")
                                    : std::nullopt;
    if (key.kind != Kind::effort || key.endpoint.empty() || strip(key.endpoint) != key.endpoint)
        return {};
    return "think_level:" + key.endpoint;
}
inline Reply sqlite_failure(int error, Extent extent, int cleanup) noexcept {
    auto primary = error & 0xff;
    return {primary == SQLITE_BUSY || primary == SQLITE_LOCKED ? Code::busy : Code::storage, error,
            cleanup, extent};
}
inline Reply sqlite_failure(int error) noexcept {
    return sqlite_failure(error, Extent::not_applied, 0);
}

using ::pal::native_v1::sqlite::Database;
using ::pal::native_v1::sqlite::Statement;
using ::pal::native_v1::sqlite::bind_text;
inline constexpr char select_sql[] =
    "SELECT setting_value FROM pal_runtime_settings WHERE setting_key=?1";
inline constexpr char upsert_sql[] =
    "INSERT INTO pal_runtime_settings(setting_key,setting_value,updated_at) VALUES(?1,?2,?3) "
    "ON CONFLICT(setting_key) DO UPDATE SET setting_value=excluded.setting_value,updated_at=excluded.updated_at";
}

inline Reply read_persisted_key(sqlite3* database, std::string key) {
    if (!database)
        return {Code::unavailable};
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(database, detail::select_sql, -1, &raw, nullptr);
    detail::Statement statement(raw);
    if (code != SQLITE_OK)
        return detail::sqlite_failure(sqlite3_extended_errcode(database));
    if (code = detail::bind_text(statement.get(), 1, key); code != SQLITE_OK)
        return detail::sqlite_failure(code);
    code = sqlite3_step(statement.get());
    if (code == SQLITE_DONE)
        return {};
    if (code != SQLITE_ROW)
        return detail::sqlite_failure(sqlite3_extended_errcode(database));
    if (sqlite3_column_type(statement.get(), 0) != SQLITE_TEXT)
        return {Code::invalid};
    auto* text = sqlite3_column_text(statement.get(), 0);
    if (!text)
        return detail::sqlite_failure(sqlite3_extended_errcode(database));
    auto count = sqlite3_column_bytes(statement.get(), 0);
    return {Code::ok, 0, 0, Extent::not_applied, std::string(text, text + count)};
}

[[nodiscard]] inline Reply read_persisted(sqlite3* database, Read value) {
    auto key = detail::setting_key(transfer::move(value).key);
    if (!key)
        return {Code::invalid};
    return read_persisted_key(database, *transfer::move(key));
}

inline Reply rollback_transaction(detail::Database* database, Reply cause,
                                  bool commit_attempted) noexcept {
    if (sqlite3_get_autocommit(database->get())) {
        if (commit_attempted)
            cause.extent = Extent::unknown;
        return cause;
    }
    auto code = sqlite3_exec(database->get(), "ROLLBACK", nullptr, nullptr, nullptr);
    if (code == SQLITE_OK)
        return cause;
    cause.cleanup_code = sqlite3_extended_errcode(database->get());
    cause.extent = Extent::unknown;
    database->reset(); // do not use a connection whose transaction could not be settled
    return cause;
}
inline Reply commit_transaction(detail::Database* database) noexcept {
    auto code = sqlite3_exec(database->get(), "COMMIT", nullptr, nullptr, nullptr);
    if (code != SQLITE_OK)
        return rollback_transaction(
            database, detail::sqlite_failure(sqlite3_extended_errcode(database->get())), true);
    return {Code::ok, 0, 0, Extent::committed};
}

class Store {
    // Single model FF owner lane. SQLite handles are not shared with the
    // Python provisioning connection or another owner thread.
    detail::Database database_;
    endpoints::RevisionCatalog catalog_revisions_;
    Reply read_key(std::string key) {
        return read_persisted_key(database_.get(), transfer::move(key));
    }
    Reply write_key(std::string key, std::string value, std::string stamp) {
        sqlite3_stmt* raw = nullptr;
        auto code = sqlite3_prepare_v2(database_.get(), detail::upsert_sql, -1, &raw, nullptr);
        detail::Statement statement(raw);
        if (code != SQLITE_OK)
            return detail::sqlite_failure(sqlite3_extended_errcode(database_.get()));
        if (code = detail::bind_text(statement.get(), 1, key); code != SQLITE_OK)
            return detail::sqlite_failure(code);
        if (code = detail::bind_text(statement.get(), 2, value); code != SQLITE_OK)
            return detail::sqlite_failure(code);
        if (code = detail::bind_text(statement.get(), 3, stamp); code != SQLITE_OK)
            return detail::sqlite_failure(code);
        code = sqlite3_step(statement.get());
        if (code != SQLITE_DONE)
            return detail::sqlite_failure(sqlite3_extended_errcode(database_.get()));
        return {};
    }
    Reply rollback(Reply cause, bool commit_attempted) noexcept {
        return rollback_transaction(&database_, transfer::move(cause), commit_attempted);
    }
    Reply rollback(Reply cause) noexcept {
        return rollback(transfer::move(cause), false);
    }

    Reply finish_transaction() noexcept {
        return commit_transaction(&database_);
    }

  public:
    [[nodiscard]] Reply configure(Configure value, bool read_only) {
        if (value.path.empty() || value.path.find('\0') != std::string::npos || database_)
            return {Code::invalid};
        sqlite3* raw = nullptr;
        auto code = sqlite3_open_v2(value.path.c_str(), &raw,
                                    (read_only ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE) |
                                        SQLITE_OPEN_NOMUTEX,
                                    nullptr);
        detail::Database candidate(raw);
        if (code != SQLITE_OK)
            return detail::sqlite_failure(code);
        if (code = sqlite3_busy_timeout(candidate.get(), 5000); code != SQLITE_OK)
            return detail::sqlite_failure(code);
        sqlite3_stmt* test = nullptr;
        code =
            sqlite3_prepare_v2(candidate.get(), read_only ? detail::select_sql : detail::upsert_sql,
                               -1, &test, nullptr);
        detail::Statement statement(test);
        if (code != SQLITE_OK)
            return detail::sqlite_failure(sqlite3_extended_errcode(candidate.get()));
        database_.reset(candidate.release());
        return {};
    }
    [[nodiscard]] Reply configure(Configure value) {
        return configure(transfer::move(value), false);
    }

    [[nodiscard]] bool switch_edges(HostEndpointPolicyInventory const* input,
                                    switch_evidence::Edges* output) const {
        auto loaded = switch_evidence::load(database_.get(), input);
        if (!loaded)
            return false;
        output->merge(*loaded);
        return loaded->empty();
    }
    [[nodiscard]] endpoints::Inventory catalog(endpoints::Query query) {
        return endpoints::read_catalog(database_.get(), query);
    }
    [[nodiscard]] endpoints::RevisionInventory catalog_revision(endpoints::RevisionQuery query) {
        return catalog_revisions_.read(database_.get(), transfer::move(query));
    }

    [[nodiscard]] Reply read(Read value) {
        if (!database_)
            return {Code::unavailable};
        auto key = detail::setting_key(transfer::move(value).key);
        if (!key)
            return {Code::invalid};
        return read_key(*transfer::move(key));
    }
    [[nodiscard]] Reply write(Write value) {
        if (!database_)
            return {Code::unavailable};
        if (value.timestamp.empty() || (value.key.kind == Kind::effort && value.value.empty()))
            return {Code::invalid};
        auto key = detail::setting_key(std::exchange(value.key, {}));
        if (!key)
            return {Code::invalid};
        auto reply = write_key(*transfer::move(key), std::exchange(value.value, {}),
                               std::exchange(value.timestamp, {}));
        if (reply)
            reply.extent = Extent::committed;
        else if ((reply.sqlite_code & 0xff) == SQLITE_IOERR)
            reply.extent = Extent::unknown;
        return reply;
    }
    [[nodiscard]] Reply commit(Commit value) {
        if (!database_)
            return {Code::unavailable};
        if (value.target.empty() || detail::strip(value.target) != value.target ||
            value.effort.empty() || value.timestamp.empty())
            return {Code::invalid};
        auto code = sqlite3_exec(database_.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
        if (code != SQLITE_OK)
            return detail::sqlite_failure(sqlite3_extended_errcode(database_.get()));
        auto current = read_key("active_llm_endpoint_id");
        if (!current)
            return rollback(transfer::move(current));
        if (detail::normalized_active(transfer::move(current).value) !=
            detail::normalized_active(std::exchange(value.expected_active, {})))
            return rollback({Code::stale});
        auto result = write_key("think_level:" + value.target, std::exchange(value.effort, {}),
                                value.timestamp);
        if (!result)
            return rollback(transfer::move(result));
        auto activated = write_key("active_llm_endpoint_id", std::exchange(value.target, {}),
                                   std::exchange(value.timestamp, {}));
        if (!activated)
            return rollback(transfer::move(activated));
        return finish_transaction();
    }
    [[nodiscard]] Reply batch(Batch value) {
        if (!database_)
            return {Code::unavailable};
        if (value.timestamp.empty() || value.writes.empty())
            return {Code::invalid};
        auto code = sqlite3_exec(database_.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
        if (code != SQLITE_OK)
            return detail::sqlite_failure(sqlite3_extended_errcode(database_.get()));
        for (auto expected = value.expected.begin(); expected != value.expected.end(); ++expected) {
            auto current = read_key(std::exchange(expected->key, {}));
            if (!current)
                return rollback(transfer::move(current));
            if (current.value != expected->value)
                return rollback({Code::stale});
        }
        for (auto entry = value.writes.begin(); entry != value.writes.end(); ++entry) {
            auto result = write_key(std::exchange(entry->key, {}), std::exchange(entry->value, {}),
                                    value.timestamp);
            if (!result)
                return rollback(transfer::move(result));
        }
        return finish_transaction();
    }
    [[nodiscard]] SnapshotReceipt snapshot(SnapshotCommand value) {
        if (!database_)
            return {{Code::unavailable}};
        bool writing = !value.writes.empty();
        if (value.keys.empty() ||
            (writing && (value.timestamp.empty() || !utf8::valid_utf8(value.timestamp))) ||
            (!writing && !value.timestamp.empty()))
            return {{Code::invalid}};
        {
            std::set<std::string_view> keys, writes;
            for (auto key = value.keys.cbegin(); key != value.keys.cend(); ++key)
                if (key->empty() || key->find('\0') != key->npos || !utf8::valid_utf8(*key) ||
                    !keys.insert(*key).second)
                    return {{Code::invalid}};
            for (auto entry = value.writes.cbegin(); entry != value.writes.cend(); ++entry)
                if (!keys.contains(entry->key) || !writes.insert(entry->key).second ||
                    !utf8::valid_utf8(entry->value))
                    return {{Code::invalid}};
        }
        auto code = sqlite3_exec(database_.get(), writing ? "BEGIN IMMEDIATE" : "BEGIN", nullptr,
                                 nullptr, nullptr);
        if (code != SQLITE_OK)
            return {detail::sqlite_failure(sqlite3_extended_errcode(database_.get()))};
        auto refuse = [this, writing](Reply cause) -> SnapshotReceipt {
            auto result = rollback(transfer::move(cause));
            if (!writing)
                result.extent = Extent::not_applied;
            return {transfer::move(result)};
        };
        auto capture = [this, keys = std::exchange(value.keys, {})]()
            -> std::variant<Reply, std::vector<Expectation>> {
            std::vector<Expectation> rows;
            rows.reserve(keys.size());
            for (auto key = keys.cbegin(); key != keys.cend(); ++key) {
                auto read = read_key(*key);
                if (!read)
                    return read;
                if (read.value && !utf8::valid_utf8(*read.value))
                    return Reply{Code::invalid};
                rows.push_back({*key, transfer::move(read).value});
            }
            return rows;
        };
        auto observed = capture();
        if (std::holds_alternative<Reply>(observed))
            return refuse(std::get<Reply>(transfer::move(observed)));
        auto initial = std::get<std::vector<Expectation>>(transfer::move(observed));
        if (!writing) {
            auto settled = finish_transaction();
            settled.extent = Extent::not_applied;
            if (!settled)
                return {transfer::move(settled)};
            return {transfer::move(settled), {}, transfer::move(initial)};
        }
        for (auto entry = value.writes.begin(); entry != value.writes.end(); ++entry) {
            auto result = write_key(std::exchange(entry->key, {}), std::exchange(entry->value, {}),
                                    value.timestamp);
            if (!result)
                return refuse(transfer::move(result));
        }
        auto updated = capture();
        if (std::holds_alternative<Reply>(updated))
            return refuse(std::get<Reply>(transfer::move(updated)));
        auto current = std::get<std::vector<Expectation>>(transfer::move(updated));
        auto settled = finish_transaction();
        if (!settled)
            return {transfer::move(settled)};
        return {transfer::move(settled), transfer::move(initial), transfer::move(current)};
    }
    [[nodiscard]] Reply apply(Command value) {
        return std::visit(
            [this](auto command) -> Reply {
                using T = decltype(command);
                if constexpr (std::is_same_v<T, Configure>)
                    return configure(transfer::move(command));
                else if constexpr (std::is_same_v<T, Read>)
                    return read(transfer::move(command));
                else if constexpr (std::is_same_v<T, Write>)
                    return write(transfer::move(command));
                else if constexpr (std::is_same_v<T, Commit>)
                    return commit(transfer::move(command));
                else
                    return batch(transfer::move(command));
            },
            transfer::move(value));
    }
};
}
