#pragma once
#include "endpoint_insert.hpp"
#include "pal_native/endpoint_presentation.hpp"

namespace pal::native_v1::model::endpoints {
enum class PresentationStage { input, open, begin, catalogue, missing, endpoint, verify, commit };
struct PresentationFault {
    PresentationStage stage;
    settings::Reply storage;
};
struct PresentationReceipt {
    settings::Reply storage;
};
using PresentationOutcome = std::variant<PresentationReceipt, PresentationFault>;

inline bool valid_presentation(PresentationPatch const& patch) {
    auto valid = [](auto const& value) {
        return !value || !*value ||
               (ir::valid_utf8(**value) && (**value).find('\0') == (**value).npos);
    };
    return !patch.empty() && valid(patch.display_name) && valid(patch.notes);
}

namespace presentation_detail {
inline settings::Reply update_row(sqlite3* db, Row const& row, std::string timestamp) {
    sqlite3_stmt* stmt = nullptr;
    auto code = sqlite3_prepare_v2(
        db,
        "UPDATE llm_endpoints SET display_name=?1,notes=?2,priority=?3,updated_at=?4 WHERE endpoint_id=?5",
        -1, &stmt, nullptr);
    sqlite::Statement statement(stmt);
    if (code != SQLITE_OK)
        return settings::detail::sqlite_failure(sqlite3_extended_errcode(db));
    if ((code = sqlite::bind_optional(stmt, 1, row.display_name)) != SQLITE_OK ||
        (code = sqlite::bind_optional(stmt, 2, row.notes)) != SQLITE_OK ||
        (code = sqlite3_bind_int64(stmt, 3, row.priority)) != SQLITE_OK ||
        (code = sqlite::bind_text(stmt, 4, timestamp)) != SQLITE_OK ||
        (code = sqlite::bind_text(stmt, 5, row.endpoint_id)) != SQLITE_OK)
        return settings::detail::sqlite_failure(code);
    if (sqlite3_step(stmt) != SQLITE_DONE)
        return settings::detail::sqlite_failure(sqlite3_extended_errcode(db));
    if (sqlite3_changes(db) != 1)
        return {settings::Code::stale};
    return {};
}
}

// The caller holds the offline runtime lease. The exact persisted row and
// all unrelated rows/settings remain the source of truth. Only these three
// fields and updated_at may change; no model image is loaded or selected.
inline PresentationOutcome update_presentation(std::string path, std::string endpoint,
                                               PresentationPatch patch) {
    auto timestamp = insert_detail::timestamp();
    if (!timestamp || path.empty() || path.find('\0') != path.npos || endpoint.empty() ||
        !ir::valid_utf8(endpoint) || endpoint.find('\0') != endpoint.npos ||
        !valid_presentation(patch))
        return PresentationFault{PresentationStage::input, {settings::Code::invalid}};
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return PresentationFault{PresentationStage::open, settings::detail::sqlite_failure(code)};
    if ((code = sqlite3_busy_timeout(raw, 5000)) != SQLITE_OK)
        return PresentationFault{PresentationStage::open, settings::detail::sqlite_failure(code)};
    if ((code = sqlite3_exec(raw, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr)) !=
        SQLITE_OK)
        return PresentationFault{PresentationStage::open,
                                 settings::detail::sqlite_failure(sqlite3_extended_errcode(raw))};
    if ((code = sqlite3_exec(raw, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr)) != SQLITE_OK)
        return PresentationFault{PresentationStage::begin,
                                 settings::detail::sqlite_failure(sqlite3_extended_errcode(raw))};
    auto fail = [&](PresentationStage stage, settings::Reply status) -> PresentationOutcome {
        return PresentationFault{stage, settings::rollback_transaction(db, std::move(status))};
    };
    auto before = read_inventory(raw, true);
    if (auto* error = std::get_if<InventoryFault>(&before))
        return fail(PresentationStage::catalogue, {error->code, error->sqlite_code});
    auto expected = std::get<PersistedInventory>(std::move(before));
    auto row = std::ranges::find(expected.rows, endpoint, &Row::endpoint_id);
    if (row == expected.rows.end())
        return fail(PresentationStage::missing, {settings::Code::invalid});
    if (patch.display_name)
        row->display_name = std::move(*patch.display_name);
    if (patch.notes)
        row->notes = std::move(*patch.notes);
    if (patch.priority)
        row->priority = *patch.priority;
    auto changes = sqlite3_total_changes(raw);
    auto updated = presentation_detail::update_row(raw, *row, std::move(*timestamp));
    if (!updated)
        return fail(PresentationStage::endpoint, std::move(updated));
    // Reject extra trigger effects even if the endpoint row itself looks right.
    if (sqlite3_total_changes(raw) - changes != 1)
        return fail(PresentationStage::verify, {settings::Code::stale});
    auto after = read_inventory(raw, true);
    if (auto* error = std::get_if<InventoryFault>(&after))
        return fail(PresentationStage::verify, {error->code, error->sqlite_code});
    auto observed = std::get<PersistedInventory>(std::move(after));
    std::ranges::sort(expected.rows, [](auto const& left, auto const& right) {
        return std::tie(left.priority, left.endpoint_id) <
               std::tie(right.priority, right.endpoint_id);
    });
    if (expected.active != observed.active || expected.rows != observed.rows)
        return fail(PresentationStage::verify, {settings::Code::stale});
    auto status = settings::commit_transaction(db);
    if (!status || status.extent != settings::Extent::committed)
        return PresentationFault{PresentationStage::commit, std::move(status)};
    return PresentationReceipt{std::move(status)};
}
}
