#pragma once
#include "endpoint_inventory.hpp"

namespace pal::native_v1::model::endpoints {
enum class EraseStage {
    input,
    open,
    begin,
    schema,
    catalogue,
    active,
    missing,
    endpoint,
    effort,
    clear_active,
    commit
};
struct EraseReceipt {
    std::string endpoint_id;
    bool active_cleared;
    settings::Reply storage;
};
struct EraseFault {
    EraseStage stage;
    settings::Reply storage;
};
using EraseOutcome = std::variant<EraseReceipt, EraseFault>;

namespace mutation_detail {
inline settings::Reply erase_row(sqlite3* db, char const* sql, std::string key, bool one) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK)
        return settings::detail::sqlite_failure(sqlite3_extended_errcode(db));
    if ((code = sqlite::bind_text(statement.get(), 1, key)) != SQLITE_OK)
        return settings::detail::sqlite_failure(code);
    if ((code = sqlite3_step(statement.get())) != SQLITE_DONE)
        return settings::detail::sqlite_failure(sqlite3_extended_errcode(db));
    auto count = sqlite3_changes(db);
    if (count > 1 || (one && count != 1))
        return {settings::Code::stale};
    return {};
}
inline EraseStage stage(InventoryStage value) noexcept {
    switch (value) {
    case InventoryStage::schema:
        return EraseStage::schema;
    case InventoryStage::catalogue:
        return EraseStage::catalogue;
    case InventoryStage::active:
        return EraseStage::active;
    case InventoryStage::open:
        return EraseStage::open;
    case InventoryStage::begin:
        return EraseStage::begin;
    case InventoryStage::finish:
        return EraseStage::commit;
    }
    return EraseStage::catalogue;
}
}

// Cold configuration transaction. The embedding holds the exact offline
// runtime lease and has refused a pending migration. This command never
// selects a replacement endpoint, deletes credentials, or loads model SOs.
inline EraseOutcome erase_persisted(std::string path, std::string endpoint_id) {
    endpoint_id = text::strip(std::move(endpoint_id));
    if (path.empty() || path.find('\0') != path.npos || endpoint_id.empty() ||
        !ir::valid_utf8(endpoint_id) || endpoint_id.find('\0') != endpoint_id.npos)
        return EraseFault{EraseStage::input, {settings::Code::invalid}};
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return EraseFault{EraseStage::open, settings::detail::sqlite_failure(code)};
    if ((code = sqlite3_busy_timeout(db.get(), 5000)) != SQLITE_OK)
        return EraseFault{EraseStage::open, settings::detail::sqlite_failure(code)};
    // Match the persisted repository's foreign-key constraint policy.
    if ((code = sqlite3_exec(db.get(), "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr)) !=
        SQLITE_OK)
        return EraseFault{EraseStage::open,
                          settings::detail::sqlite_failure(sqlite3_extended_errcode(db.get()))};
    if ((code = sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr)) != SQLITE_OK)
        return EraseFault{EraseStage::begin,
                          settings::detail::sqlite_failure(sqlite3_extended_errcode(db.get()))};
    auto fail = [&](EraseStage stage, settings::Reply status) -> EraseOutcome {
        return EraseFault{stage, settings::rollback_transaction(db, std::move(status))};
    };
    // Schema, catalogue, existence and active selection are inspected under
    // the same SQLite writer transaction as all three possible removals.
    auto inventory = read_inventory(db.get(), true);
    if (auto* failure = std::get_if<InventoryFault>(&inventory))
        return fail(mutation_detail::stage(failure->stage), {failure->code, failure->sqlite_code});
    auto snapshot = std::get<PersistedInventory>(std::move(inventory));
    if (std::ranges::none_of(snapshot.rows,
                             [&](auto const& row) { return row.endpoint_id == endpoint_id; }))
        return fail(EraseStage::missing, {settings::Code::invalid});
    bool active = snapshot.active == endpoint_id;
    auto status = mutation_detail::erase_row(
        db.get(), "DELETE FROM llm_endpoints WHERE endpoint_id=?1", endpoint_id, true);
    if (!status)
        return fail(EraseStage::endpoint, std::move(status));
    auto effort_key = settings::detail::setting_key({settings::Kind::effort, endpoint_id});
    if (!effort_key)
        return fail(EraseStage::effort, {settings::Code::invalid});
    constexpr char erase_setting[] = "DELETE FROM pal_runtime_settings WHERE setting_key=?1";
    status = mutation_detail::erase_row(db.get(), erase_setting, std::move(*effort_key), false);
    if (!status)
        return fail(EraseStage::effort, std::move(status));
    if (active) {
        auto active_key = settings::detail::setting_key({settings::Kind::active, ""});
        if (!active_key)
            return fail(EraseStage::clear_active, {settings::Code::invalid});
        status = mutation_detail::erase_row(db.get(), erase_setting, std::move(*active_key), true);
        if (!status)
            return fail(EraseStage::clear_active, std::move(status));
    }
    status = settings::commit_transaction(db);
    if (!status || status.extent != settings::Extent::committed)
        return EraseFault{EraseStage::commit, std::move(status)};
    return EraseReceipt{std::move(endpoint_id), active, std::move(status)};
}
}
