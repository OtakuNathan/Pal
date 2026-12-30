#pragma once
#include "../include/pal_native/transfer.hpp"
#include "endpoint_write.hpp"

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
    if (code = sqlite::bind_text(statement.get(), 1, key); code != SQLITE_OK)
        return settings::detail::sqlite_failure(code);
    if (code = sqlite3_step(statement.get()); code != SQLITE_DONE)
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
inline EraseOutcome erase_persisted(std::string path, std::string requested) {
    auto endpoint_id = text::strip(transfer::move(requested));
    if (path.empty() || path.find('\0') != path.npos || endpoint_id.empty() ||
        !ir::valid_utf8(endpoint_id) || endpoint_id.find('\0') != endpoint_id.npos)
        return EraseFault{EraseStage::input, {settings::Code::invalid}};
    OfflineWrite<EraseStage, EraseFault> write;
    if (auto failed = write.begin(transfer::move(path)))
        return *transfer::move(failed);
    auto* raw = write.get();
    // Schema, catalogue, existence and active selection are inspected under
    // the same SQLite writer transaction as all three possible removals.
    auto inventory = read_inventory(raw, true);
    if (auto* failure = std::get_if<InventoryFault>(&inventory))
        return write.reject(mutation_detail::stage(failure->stage),
                            {failure->code, failure->sqlite_code});
    auto snapshot = std::get<PersistedInventory>(transfer::move(inventory));
    if (std::ranges::find(snapshot.rows, endpoint_id, &Row::endpoint_id) == snapshot.rows.end())
        return write.reject(EraseStage::missing, {settings::Code::invalid});
    bool active = snapshot.active == endpoint_id;
    auto status = mutation_detail::erase_row(raw, "DELETE FROM llm_endpoints WHERE endpoint_id=?1",
                                             endpoint_id, true);
    if (!status)
        return write.reject(EraseStage::endpoint, transfer::move(status));
    auto effort_key = settings::detail::setting_key({settings::Kind::effort, endpoint_id});
    if (!effort_key)
        return write.reject(EraseStage::effort, {settings::Code::invalid});
    static constexpr char erase_setting[] = "DELETE FROM pal_runtime_settings WHERE setting_key=?1";
    if (auto status =
            mutation_detail::erase_row(raw, erase_setting, *transfer::move(effort_key), false);
        !status)
        return write.reject(EraseStage::effort, transfer::move(status));
    if (active) {
        auto active_key = settings::detail::setting_key({settings::Kind::active, ""});
        if (!active_key)
            return write.reject(EraseStage::clear_active, {settings::Code::invalid});
        if (auto status =
                mutation_detail::erase_row(raw, erase_setting, *transfer::move(active_key), true);
            !status)
            return write.reject(EraseStage::clear_active, transfer::move(status));
    }
    auto commit = write.commit();
    if (!commit || commit.extent != settings::Extent::committed)
        return EraseFault{EraseStage::commit, transfer::move(commit)};
    return EraseReceipt{transfer::move(endpoint_id), active, transfer::move(commit)};
}
}
