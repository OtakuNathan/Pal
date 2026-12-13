#pragma once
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
        : source_(std::move(transition.source)), target_(std::move(transition.target).take()) {}
    friend struct ::pal::native_v1::bootstrap::EndpointReplacementOwner;

  public:
    ReplacementAdmission(ReplacementAdmission const&) = delete;
    ReplacementAdmission& operator=(ReplacementAdmission const&) = delete;
    ReplacementAdmission(ReplacementAdmission&&) noexcept = default;
    [[nodiscard]] std::pair<Row, Row> take() && noexcept {
        return {std::move(source_), std::move(target_)};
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
inline settings::Reply update_row(sqlite3* db, Row const& row, std::string timestamp) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, update_sql, -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK)
        return settings::detail::sqlite_failure(sqlite3_extended_errcode(db));
    int index = 1;
#define PAL_ENDPOINT_BIND(expression)                                                              \
    if ((code = (expression)) != SQLITE_OK)                                                        \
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
    if ((code = sqlite::bind_text(raw, index++, timestamp)) != SQLITE_OK ||
        (code = sqlite::bind_text(raw, index++, row.endpoint_id)) != SQLITE_OK)
        return settings::detail::sqlite_failure(code);
    if (index - 1 != sqlite3_bind_parameter_count(raw))
        return {settings::Code::invalid};
    if (sqlite3_step(raw) != SQLITE_DONE)
        return settings::detail::sqlite_failure(sqlite3_extended_errcode(db));
    if (sqlite3_changes(db) != 1)
        return {settings::Code::stale};
    return {};
}
}
// The operator's offline lease and the relevant history exclusion remain
// held by the enclosing owner until this exact transaction settles.
inline ReplacementOutcome replace_persisted(std::string path, ReplacementAdmission admission) {
    auto [source, target] = std::move(admission).take();
    auto timestamp = insert_detail::timestamp();
    if (!timestamp || path.empty() || path.find('\0') != path.npos || source.endpoint_id.empty() ||
        source.endpoint_id != target.endpoint_id || source.provider != target.provider ||
        source.model_id != target.model_id)
        return ReplacementFault{ReplacementStage::input, {settings::Code::invalid}};
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return ReplacementFault{ReplacementStage::open, settings::detail::sqlite_failure(code)};
    if ((code = sqlite3_busy_timeout(raw, 5000)) != SQLITE_OK)
        return ReplacementFault{ReplacementStage::open, settings::detail::sqlite_failure(code)};
    if ((code = sqlite3_exec(raw, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr)) !=
        SQLITE_OK)
        return ReplacementFault{ReplacementStage::open,
                                settings::detail::sqlite_failure(sqlite3_extended_errcode(raw))};
    if ((code = sqlite3_exec(raw, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr)) != SQLITE_OK)
        return ReplacementFault{ReplacementStage::begin,
                                settings::detail::sqlite_failure(sqlite3_extended_errcode(raw))};
    auto fail = [&](ReplacementStage stage, settings::Reply status) -> ReplacementOutcome {
        return ReplacementFault{stage, settings::rollback_transaction(db, std::move(status))};
    };
    auto before = read_inventory(raw, true);
    if (auto* error = std::get_if<InventoryFault>(&before))
        return fail(ReplacementStage::catalogue, {error->code, error->sqlite_code});
    auto expected = std::get<PersistedInventory>(std::move(before));
    auto row = std::ranges::find(expected.rows, source.endpoint_id, &Row::endpoint_id);
    if (row == expected.rows.end())
        return fail(ReplacementStage::missing, {settings::Code::stale});
    if (*row != source)
        return fail(ReplacementStage::stale, {settings::Code::stale});
    auto changes = sqlite3_total_changes(raw);
    auto updated = replace_detail::update_row(raw, target, std::move(*timestamp));
    if (!updated)
        return fail(ReplacementStage::endpoint, std::move(updated));
    if (sqlite3_total_changes(raw) - changes != 1)
        return fail(ReplacementStage::verify, {settings::Code::stale});
    auto after = read_inventory(raw, true);
    if (auto* error = std::get_if<InventoryFault>(&after))
        return fail(ReplacementStage::verify, {error->code, error->sqlite_code});
    *row = std::move(target);
    std::ranges::sort(expected.rows, [](auto const& a, auto const& b) {
        return std::tie(a.priority, a.endpoint_id) < std::tie(b.priority, b.endpoint_id);
    });
    auto observed = std::get<PersistedInventory>(std::move(after));
    if (expected.active != observed.active || expected.rows != observed.rows)
        return fail(ReplacementStage::verify, {settings::Code::stale});
    auto status = settings::commit_transaction(db);
    if (!status || status.extent != settings::Extent::committed)
        return ReplacementFault{ReplacementStage::commit, std::move(status)};
    return ReplacementReceipt{std::move(status)};
}
}
