#pragma once
#include "../include/pal_native/transfer.hpp"
#include "endpoint_insert.hpp"

namespace pal::native_v1::bootstrap {
struct EndpointReplacementOwner;
}
namespace pal::native_v1::model::endpoints {
// Only the enclosing offline owner can mint the checked storage input.
// A cold SO declaration or a prior read-only diagnostic is not permission.
class ReplacementAdmission {
    Row source_, target_;
    explicit ReplacementAdmission(ColdEndpointTransition transition)
        : source_(std::exchange(transition.source, {})),
          target_(transfer::move(transition).target.take()) {}
    friend struct ::pal::native_v1::bootstrap::EndpointReplacementOwner;

  public:
    ReplacementAdmission(ReplacementAdmission const&) = delete;
    ReplacementAdmission& operator=(ReplacementAdmission const&) = delete;
    ReplacementAdmission(ReplacementAdmission&&) noexcept = default;
    [[nodiscard]] std::pair<Row, Row> take() && noexcept {
        return {std::exchange(source_, {}), std::exchange(target_, {})};
    }
};
enum class ReplacementStage {
    input,
    open,
    begin,
    catalogue,
    missing,
    stale,
    endpoint,
    verify,
    commit
};
struct ReplacementFault {
    ReplacementStage stage;
    settings::Reply storage;
};
struct ReplacementReceipt {
    settings::Reply storage;
};
using ReplacementOutcome = std::variant<ReplacementReceipt, ReplacementFault>;

namespace replace_detail {
inline constexpr char update_sql[] = "UPDATE llm_endpoints SET "
#define PAL_ENDPOINT_TEXT(field) #field "=?,"
#define PAL_ENDPOINT_OPTIONAL_TEXT(field) PAL_ENDPOINT_TEXT(field)
#define PAL_ENDPOINT_OPTIONAL_INT(field) PAL_ENDPOINT_TEXT(field)
#define PAL_ENDPOINT_INT(field) PAL_ENDPOINT_TEXT(field)
#define PAL_ENDPOINT_BOOL(field) PAL_ENDPOINT_TEXT(field)
#define PAL_ENDPOINT_JSON(field) PAL_ENDPOINT_TEXT(field)
#include "pal_native/endpoint_catalog_fields.def"
#undef PAL_ENDPOINT_TEXT
#undef PAL_ENDPOINT_OPTIONAL_TEXT
#undef PAL_ENDPOINT_OPTIONAL_INT
#undef PAL_ENDPOINT_INT
#undef PAL_ENDPOINT_BOOL
#undef PAL_ENDPOINT_JSON
                                     "updated_at=? WHERE endpoint_id=?";
struct PendingUpdate {
    Row row;
    settings::Reply update(sqlite3* db, std::string timestamp) const {
        sqlite3_stmt* raw = nullptr;
        auto code = sqlite3_prepare_v2(db, update_sql, -1, &raw, nullptr);
        sqlite::Statement statement(raw);
        if (code != SQLITE_OK)
            return settings::detail::sqlite_failure(sqlite3_extended_errcode(db));
        int index = 1;
#define PAL_ENDPOINT_BIND(expression)                                                              \
    if (code = (expression); code != SQLITE_OK)                                                    \
        return settings::detail::sqlite_failure(code);
#define PAL_ENDPOINT_TEXT(field) PAL_ENDPOINT_BIND(sqlite::bind_text(raw, index++, row.field))
#define PAL_ENDPOINT_OPTIONAL_TEXT(field)                                                          \
    PAL_ENDPOINT_BIND(sqlite::bind_optional(raw, index++, row.field))
#define PAL_ENDPOINT_OPTIONAL_INT(field)                                                           \
    PAL_ENDPOINT_BIND(row.field ? sqlite3_bind_int64(raw, index++, *row.field)                     \
                                : sqlite3_bind_null(raw, index++))
#define PAL_ENDPOINT_INT(field) PAL_ENDPOINT_BIND(sqlite3_bind_int64(raw, index++, row.field))
#define PAL_ENDPOINT_BOOL(field) PAL_ENDPOINT_INT(field)
#define PAL_ENDPOINT_JSON(field) PAL_ENDPOINT_TEXT(field)
#include "pal_native/endpoint_catalog_fields.def"
#undef PAL_ENDPOINT_BIND
#undef PAL_ENDPOINT_TEXT
#undef PAL_ENDPOINT_OPTIONAL_TEXT
#undef PAL_ENDPOINT_OPTIONAL_INT
#undef PAL_ENDPOINT_INT
#undef PAL_ENDPOINT_BOOL
#undef PAL_ENDPOINT_JSON
        if (code = sqlite::bind_text(raw, index++, timestamp); code != SQLITE_OK)
            return settings::detail::sqlite_failure(code);
        if (code = sqlite::bind_text(raw, index++, row.endpoint_id); code != SQLITE_OK)
            return settings::detail::sqlite_failure(code);
        if (index - 1 != sqlite3_bind_parameter_count(raw))
            return {settings::Code::invalid};
        if (sqlite3_step(raw) != SQLITE_DONE)
            return settings::detail::sqlite_failure(sqlite3_extended_errcode(db));
        if (sqlite3_changes(db) != 1)
            return {settings::Code::stale};
        return {};
    }
};
}
// The operator's offline lease and the relevant history exclusion remain
// held by the enclosing owner until this exact transaction settles.
inline ReplacementOutcome replace_persisted(std::string path, ReplacementAdmission admission) {
    auto admitted = transfer::move(admission).take();
    auto source = std::exchange(admitted.first, {});
    replace_detail::PendingUpdate pending{transfer::move(admitted).second};
    auto timestamp = insert_detail::timestamp();
    if (!timestamp || path.empty() || path.find('\0') != path.npos || source.endpoint_id.empty() ||
        source.endpoint_id != pending.row.endpoint_id || source.provider != pending.row.provider ||
        source.model_id != pending.row.model_id)
        return ReplacementFault{ReplacementStage::input, {settings::Code::invalid}};
    OfflineWrite<ReplacementStage, ReplacementFault> write;
    if (auto failed = write.begin(transfer::move(path)))
        return *transfer::move(failed);
    auto* raw = write.get();
    auto before = read_inventory(raw, true);
    if (auto* error = std::get_if<InventoryFault>(&before))
        return write.reject(ReplacementStage::catalogue, {error->code, error->sqlite_code});
    auto expected = std::get<PersistedInventory>(transfer::move(before));
    auto row = std::ranges::find(expected.rows, source.endpoint_id, &Row::endpoint_id);
    if (row == expected.rows.end())
        return write.reject(ReplacementStage::missing, {settings::Code::stale});
    if (!row->matches(&source))
        return write.reject(ReplacementStage::stale, {settings::Code::stale});
    auto changes = sqlite3_total_changes(raw);
    auto updated = pending.update(raw, *transfer::move(timestamp));
    if (!updated)
        return write.reject(ReplacementStage::endpoint, transfer::move(updated));
    if (sqlite3_total_changes(raw) - changes != 1)
        return write.reject(ReplacementStage::verify, {settings::Code::stale});
    auto after = read_inventory(raw, true);
    if (auto* error = std::get_if<InventoryFault>(&after))
        return write.reject(ReplacementStage::verify, {error->code, error->sqlite_code});
    expected.rows.erase(row);
    expected.rows.push_back(transfer::move(pending).row);
    expected.sort();
    auto observed = std::get<PersistedInventory>(transfer::move(after));
    if (!expected.matches(&observed))
        return write.reject(ReplacementStage::verify, {settings::Code::stale});
    auto status = write.commit();
    if (!status || status.extent != settings::Extent::committed)
        return ReplacementFault{ReplacementStage::commit, transfer::move(status)};
    return ReplacementReceipt{transfer::move(status)};
}
}
