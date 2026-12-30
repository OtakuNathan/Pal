#pragma once
#include "../include/pal_native/transfer.hpp"
#include "endpoint_write.hpp"
#include "pal_native/cold_endpoint_policy.hpp"
#include <ctime>
#include <tuple>
#include <utility>

namespace pal::native_v1::bootstrap {
struct EndpointInitialSelectionOwner;
}
namespace pal::native_v1::model::endpoints {
namespace insert_detail {
inline bool scalar(std::string_view input, std::string* target) {
    auto parsed = ir::parse_json(input);
    auto* value = std::get_if<ir::Json>(&parsed);
    if (!value || !value->is_string())
        return false;
    target->assign(value->get<std::string>());
    return ir::valid_utf8(*target) && target->find('\0') == target->npos;
}
inline bool scalar(std::string_view input, std::int64_t* target) {
    auto parsed = ir::parse_json(input);
    auto* value = std::get_if<ir::Json>(&parsed);
    if (!value || !value->is_number_integer())
        return false;
    if (value->is_number_unsigned() &&
        value->get<std::uint64_t>() >
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        return false;
    *target = value->get<std::int64_t>();
    return true;
}
inline bool scalar(std::string_view input, bool* target) {
    auto parsed = ir::parse_json(input);
    auto* value = std::get_if<ir::Json>(&parsed);
    if (!value || !value->is_boolean())
        return false;
    *target = value->get<bool>();
    return true;
}
template <class T> bool scalar(std::string_view input, std::optional<T>* target) {
    if (input == "null") {
        target->reset();
        return true;
    }
    T value{};
    if (!scalar(input, &value))
        return false;
    target->emplace(transfer::move(value));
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
    for (auto member = (*members).begin(); member != (*members).end(); ++member)
        fields.emplace(std::exchange(member->key, {}), std::exchange(member->value, {}));
    Row row;
#define PAL_ENDPOINT_SCALAR(field)                                                                 \
    if (auto it = fields.find(#field);                                                             \
        it == fields.end() || !insert_detail::scalar(it->second, &row.field))                      \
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
        row.field.assign(std::exchange(it->second, {}));                                           \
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
    auto decoded = decode_declaration(transfer::move(row));
    auto* declaration = std::get_if<Declaration>(&decoded);
    if (!declaration || !declaration->image)
        return {};
    auto const* stored = &declaration->persisted;
    // The declaration interface accepts canonical lists, not a second
    // normalization policy that could silently change the stored contract.
    auto canonical = [](std::string_view raw, std::vector<std::string> const* expected) {
        auto parsed = ir::parse_json(raw);
        auto* actual = std::get_if<ir::Json>(&parsed);
        return actual && *actual == ir::Json(*expected);
    };
    if (stored->default_thinking_level != declaration->default_level ||
        !canonical(stored->thinking_levels_blob, &declaration->levels) ||
        !canonical(stored->input_modalities_blob, &declaration->input_modalities) ||
        !canonical(stored->output_modalities_blob, &declaration->output_modalities))
        return {};
    return std::get<Declaration>(transfer::move(decoded)).persisted;
}

// Only the offline bootstrap owner may construct this authorization,
// after proving first selection under the runtime and role fences.
class InitialSelectionAdmission {
    friend struct ::pal::native_v1::bootstrap::EndpointInitialSelectionOwner;
    std::string endpoint_;
    explicit InitialSelectionAdmission(std::string endpoint)
        : endpoint_(transfer::move(endpoint)) {}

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
struct PendingInsert {
    Row row;
    settings::Reply insert(sqlite3* db, std::string timestamp) const {
        sqlite3_stmt* raw = nullptr;
        auto code = sqlite3_prepare_v2(db, insert_sql, -1, &raw, nullptr);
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
        if (code = sqlite::bind_text(raw, index++, timestamp); code != SQLITE_OK)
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
namespace insert_detail {
inline settings::Reply insert_initial_selection(sqlite3* db, std::string endpoint,
                                                std::string timestamp) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, settings::detail::upsert_sql, -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK)
        return settings::detail::sqlite_failure(code);
    if (code = sqlite::bind_text(raw, 1, "active_llm_endpoint_id"); code != SQLITE_OK)
        return settings::detail::sqlite_failure(code);
    if (code = sqlite::bind_text(raw, 2, endpoint); code != SQLITE_OK)
        return settings::detail::sqlite_failure(code);
    if (code = sqlite::bind_text(raw, 3, timestamp); code != SQLITE_OK)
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
                                      std::optional<InitialSelectionAdmission> selection) {
    insert_detail::PendingInsert pending{transfer::move(admission).take()};
    const bool select = selection.has_value();
    if (select &&
        (!pending.row.enabled || (*transfer::move(selection)).take() != pending.row.endpoint_id))
        return InsertFault{InsertStage::selection, {settings::Code::invalid}};
    auto timestamp = insert_detail::timestamp();
    if (pending.row.endpoint_id.empty() || !timestamp || path.empty() ||
        path.find('\0') != path.npos)
        return InsertFault{InsertStage::input, {settings::Code::invalid}};
    OfflineWrite<InsertStage, InsertFault> write;
    if (auto failed = write.begin(transfer::move(path)))
        return *transfer::move(failed);
    auto* raw = write.get();
    auto before = read_inventory(raw, true);
    if (auto* error = std::get_if<InventoryFault>(&before))
        return write.reject(InsertStage::catalogue, {error->code, error->sqlite_code});
    auto snapshot = std::get<PersistedInventory>(transfer::move(before));
    if (std::ranges::find(snapshot.rows, pending.row.endpoint_id, &Row::endpoint_id) !=
        snapshot.rows.end())
        return write.reject(InsertStage::exists, {settings::Code::stale});
    if (select && snapshot.active)
        return write.reject(InsertStage::selection, {settings::Code::stale});
    auto changes = sqlite3_total_changes(raw);
    auto status = pending.insert(raw, *timestamp);
    if (!status)
        return write.reject(InsertStage::endpoint, transfer::move(status));
    if (select) {
        if (auto status = insert_detail::insert_initial_selection(raw, pending.row.endpoint_id,
                                                                  *transfer::move(timestamp));
            !status)
            return write.reject(InsertStage::selection, transfer::move(status));
        auto observed = settings::read_persisted_key(raw, "active_llm_endpoint_id");
        if (!observed)
            return write.reject(InsertStage::verify, transfer::move(observed));
        if (observed.value != pending.row.endpoint_id)
            return write.reject(InsertStage::verify, {settings::Code::stale});
        snapshot.active.emplace(pending.row.endpoint_id);
    }
    // Reject trigger/cascade side effects. Exact row readback proves the
    // stored representation, not just that SQLite reported a write.
    if (sqlite3_total_changes(raw) - changes != (select ? 2 : 1))
        return write.reject(InsertStage::verify, {settings::Code::stale});
    auto after = read_inventory(raw, true);
    if (auto* error = std::get_if<InventoryFault>(&after))
        return write.reject(InsertStage::verify, {error->code, error->sqlite_code});
    auto observed = std::get<PersistedInventory>(transfer::move(after));
    snapshot.rows.push_back(transfer::move(pending).row);
    snapshot.sort();
    if (!snapshot.matches(&observed))
        return write.reject(InsertStage::verify, {settings::Code::stale});
    auto commit = write.commit();
    if (!commit || commit.extent != settings::Extent::committed)
        return InsertFault{InsertStage::commit, transfer::move(commit)};
    return InsertReceipt{transfer::move(commit)};
}
}
