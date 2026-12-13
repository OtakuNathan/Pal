#pragma once
#include "endpoint_inventory.hpp"
#include "pal_native/cold_endpoint_policy.hpp"
#include <ctime>
#include <tuple>
#include <utility>

namespace pal::native_v1::bootstrap {
struct EndpointInitialSelectionOwner;
}
namespace pal::native_v1::model::endpoints {
namespace insert_detail {
inline bool scalar(std::string_view input, std::string& target) {
    auto parsed = ir::parse_json(input);
    auto* value = std::get_if<ir::Json>(&parsed);
    if (!value || !value->is_string())
        return false;
    target = value->get<std::string>();
    return ir::valid_utf8(target) && target.find('\0') == target.npos;
}
inline bool scalar(std::string_view input, std::int64_t& target) {
    auto parsed = ir::parse_json(input);
    auto* value = std::get_if<ir::Json>(&parsed);
    if (!value || !value->is_number_integer())
        return false;
    if (value->is_number_unsigned() &&
        value->get<std::uint64_t>() >
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        return false;
    target = value->get<std::int64_t>();
    return true;
}
inline bool scalar(std::string_view input, bool& target) {
    auto parsed = ir::parse_json(input);
    auto* value = std::get_if<ir::Json>(&parsed);
    if (!value || !value->is_boolean())
        return false;
    target = value->get<bool>();
    return true;
}
template <class T> bool scalar(std::string_view input, std::optional<T>& target) {
    if (input == "null") {
        target.reset();
        return true;
    }
    T value{};
    if (!scalar(input, value))
        return false;
    target = std::move(value);
    return true;
}
inline std::optional<std::string> timestamp() {
    auto now = std::time(nullptr);
    std::tm time{};
    char buffer[40]{};
    if (now == std::time_t(-1) || !gmtime_r(&now, &time) ||
        !std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S+00:00", &time))
        return {};
    return std::string(buffer);
}
}
// Complete canonical row input, not a provider setup wizard. Opaque
// discovery JSON retains its exact numeric lexemes and never enters the
// request policy numeric domain. No credential material is provisioned.
inline std::optional<Row> parse_insert_declaration(std::string input) {
    auto split = ir::split_json_object_strict(input);
    auto* members = std::get_if<ir::JsonObjectMembers>(&split);
    if (!members)
        return {};
    std::map<std::string, std::string, std::less<>> fields;
    for (auto& member : *members)
        fields.emplace(std::move(member.key), std::move(member.value));
    Row row;
#define PAL_ENDPOINT_SCALAR(field)                                                                 \
    if (auto it = fields.find(#field);                                                             \
        it == fields.end() || !insert_detail::scalar(it->second, row.field))                       \
        return {};                                                                                 \
    else                                                                                           \
        fields.erase(it);
#define PAL_ENDPOINT_TEXT(field) PAL_ENDPOINT_SCALAR(field)
#define PAL_ENDPOINT_OPTIONAL_TEXT(field) PAL_ENDPOINT_SCALAR(field)
#define PAL_ENDPOINT_OPTIONAL_INT(field) PAL_ENDPOINT_SCALAR(field)
#define PAL_ENDPOINT_INT(field) PAL_ENDPOINT_SCALAR(field)
#define PAL_ENDPOINT_BOOL(field) PAL_ENDPOINT_SCALAR(field)
#define PAL_ENDPOINT_JSON(field)                                                                   \
    if (auto it = fields.find(#field); it == fields.end())                                         \
        return {};                                                                                 \
    else {                                                                                         \
        row.field = std::move(it->second);                                                         \
        fields.erase(it);                                                                          \
    }
#include "pal_native/endpoint_catalog_fields.def"
#undef PAL_ENDPOINT_SCALAR
#undef PAL_ENDPOINT_TEXT
#undef PAL_ENDPOINT_OPTIONAL_TEXT
#undef PAL_ENDPOINT_OPTIONAL_INT
#undef PAL_ENDPOINT_INT
#undef PAL_ENDPOINT_BOOL
#undef PAL_ENDPOINT_JSON
    if (!fields.empty())
        return {};
    auto decoded = decode_declaration(std::move(row));
    auto* declaration = std::get_if<Declaration>(&decoded);
    if (!declaration || !declaration->image)
        return {};
    auto const& stored = declaration->persisted;
    // The declaration interface accepts canonical lists, not a second
    // normalization policy that could silently change the stored contract.
    auto canonical = [](std::string_view raw, std::vector<std::string> const& expected) {
        auto parsed = ir::parse_json(raw);
        auto* actual = std::get_if<ir::Json>(&parsed);
        return actual && *actual == ir::Json(expected);
    };
    if (stored.default_thinking_level != declaration->default_level ||
        !canonical(stored.thinking_levels_blob, declaration->levels) ||
        !canonical(stored.input_modalities_blob, declaration->input_modalities) ||
        !canonical(stored.output_modalities_blob, declaration->output_modalities))
        return {};
    return std::move(declaration->persisted);
}

// Only the offline bootstrap owner may construct this authorization,
// after proving first selection under the runtime and role fences.
class InitialSelectionAdmission {
    friend struct ::pal::native_v1::bootstrap::EndpointInitialSelectionOwner;
    std::string endpoint_;
    explicit InitialSelectionAdmission(std::string endpoint) : endpoint_(std::move(endpoint)) {}

  public:
    InitialSelectionAdmission(InitialSelectionAdmission const&) = delete;
    InitialSelectionAdmission& operator=(InitialSelectionAdmission const&) = delete;
    InitialSelectionAdmission(InitialSelectionAdmission&& other) noexcept
        : endpoint_(std::exchange(other.endpoint_, {})) {}
    [[nodiscard]] std::string take() && noexcept {
        return std::exchange(endpoint_, {});
    }
};
enum class InsertStage {
    input,
    open,
    begin,
    catalogue,
    exists,
    endpoint,
    verify,
    commit,
    selection
};
struct InsertFault {
    InsertStage stage;
    settings::Reply storage;
};
struct InsertReceipt {
    settings::Reply storage;
};
using InsertOutcome = std::variant<InsertReceipt, InsertFault>;

namespace insert_detail {
inline constexpr char insert_sql[] = "INSERT INTO llm_endpoints("
#define PAL_ENDPOINT_TEXT(field) #field ","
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
                                     "created_at,updated_at) VALUES("
#define PAL_ENDPOINT_TEXT(field) "?,"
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
                                     "?,?)";
inline settings::Reply insert_row(sqlite3* db, Row const& row, std::string timestamp) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, insert_sql, -1, &raw, nullptr);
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
        (code = sqlite::bind_text(raw, index++, timestamp)) != SQLITE_OK)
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
namespace insert_detail {
inline settings::Reply insert_initial_selection(sqlite3* db, std::string endpoint,
                                                std::string timestamp) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, settings::detail::upsert_sql, -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK)
        return settings::detail::sqlite_failure(code);
    if ((code = sqlite::bind_text(raw, 1, "active_llm_endpoint_id")) != SQLITE_OK ||
        (code = sqlite::bind_text(raw, 2, endpoint)) != SQLITE_OK ||
        (code = sqlite::bind_text(raw, 3, timestamp)) != SQLITE_OK)
        return settings::detail::sqlite_failure(code);
    if (sqlite3_step(raw) != SQLITE_DONE)
        return settings::detail::sqlite_failure(sqlite3_extended_errcode(db));
    if (sqlite3_changes(db) != 1)
        return {settings::Code::stale};
    return {};
}
}
// Cold insertion only. Initial selection requires a separate single-use
// admission; no existing active model, effort or secrets are changed.
inline InsertOutcome insert_persisted(std::string path, ColdEndpointAdmission admission,
                                      std::optional<InitialSelectionAdmission> selection = {}) {
    auto row = std::move(admission).take();
    if (selection && (!row.enabled || std::move(*selection).take() != row.endpoint_id))
        return InsertFault{InsertStage::selection, {settings::Code::invalid}};
    auto timestamp = insert_detail::timestamp();
    if (row.endpoint_id.empty() || !timestamp || path.empty() || path.find('\0') != path.npos)
        return InsertFault{InsertStage::input, {settings::Code::invalid}};
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return InsertFault{InsertStage::open, settings::detail::sqlite_failure(code)};
    if ((code = sqlite3_busy_timeout(raw, 5000)) != SQLITE_OK)
        return InsertFault{InsertStage::open, settings::detail::sqlite_failure(code)};
    if ((code = sqlite3_exec(raw, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr)) !=
        SQLITE_OK)
        return InsertFault{InsertStage::open,
                           settings::detail::sqlite_failure(sqlite3_extended_errcode(raw))};
    if ((code = sqlite3_exec(raw, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr)) != SQLITE_OK)
        return InsertFault{InsertStage::begin,
                           settings::detail::sqlite_failure(sqlite3_extended_errcode(raw))};
    auto fail = [&](InsertStage stage, settings::Reply status) -> InsertOutcome {
        return InsertFault{stage, settings::rollback_transaction(db, std::move(status))};
    };
    auto before = read_inventory(raw, true);
    if (auto* error = std::get_if<InventoryFault>(&before))
        return fail(InsertStage::catalogue, {error->code, error->sqlite_code});
    auto snapshot = std::get<PersistedInventory>(std::move(before));
    if (std::ranges::any_of(snapshot.rows, [&](auto const& existing) {
            return existing.endpoint_id == row.endpoint_id;
        }))
        return fail(InsertStage::exists, {settings::Code::stale});
    if (selection && snapshot.active)
        return fail(InsertStage::selection, {settings::Code::stale});
    auto changes = sqlite3_total_changes(raw);
    auto status = insert_detail::insert_row(raw, row, *timestamp);
    if (!status)
        return fail(InsertStage::endpoint, std::move(status));
    if (selection) {
        status =
            insert_detail::insert_initial_selection(raw, row.endpoint_id, std::move(*timestamp));
        if (!status)
            return fail(InsertStage::selection, std::move(status));
        auto observed = settings::read_persisted_key(raw, "active_llm_endpoint_id");
        if (!observed)
            return fail(InsertStage::verify, std::move(observed));
        if (observed.value != row.endpoint_id)
            return fail(InsertStage::verify, {settings::Code::stale});
        snapshot.active = row.endpoint_id;
    }
    // Reject trigger/cascade side effects. Exact row readback proves the
    // stored representation, not just that SQLite reported a write.
    if (sqlite3_total_changes(raw) - changes != (selection ? 2 : 1))
        return fail(InsertStage::verify, {settings::Code::stale});
    auto after = read_inventory(raw, true);
    if (auto* error = std::get_if<InventoryFault>(&after))
        return fail(InsertStage::verify, {error->code, error->sqlite_code});
    auto observed = std::get<PersistedInventory>(std::move(after));
    snapshot.rows.push_back(std::move(row));
    std::ranges::sort(snapshot.rows, [](auto const& left, auto const& right) {
        return std::tie(left.priority, left.endpoint_id) <
               std::tie(right.priority, right.endpoint_id);
    });
    if (snapshot.active != observed.active || snapshot.rows != observed.rows)
        return fail(InsertStage::verify, {settings::Code::stale});
    status = settings::commit_transaction(db);
    if (!status || status.extent != settings::Extent::committed)
        return InsertFault{InsertStage::commit, std::move(status)};
    return InsertReceipt{std::move(status)};
}
}
