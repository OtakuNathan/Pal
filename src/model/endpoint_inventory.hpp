#pragma once
#include "../include/pal_native/drain.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "endpoint_declaration.hpp"
#include "settings_store.hpp"

namespace pal::native_v1::model::endpoints {
enum class InventoryStage { open, begin, schema, catalogue, active, finish };
struct InventoryFault {
    InventoryStage stage;
    settings::Code code;
    int sqlite_code = 0;
};
struct PersistedInventory {
    std::optional<std::string> active;
    std::vector<Row> rows;
    void sort() {
        std::ranges::sort(rows, {}, &Row::order_key);
    }
    bool matches(PersistedInventory const* other) const noexcept {
        if (active != other->active || rows.size() != other->rows.size())
            return false;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (!rows[i].matches(&other->rows[i]))
                return false;
        return true;
    }
};
using InventoryOutcome = std::variant<PersistedInventory, InventoryFault>;

namespace inventory_detail {
inline constexpr std::string_view identity_check =
    "provider GLOB '[a-z]*' AND provider NOT GLOB '*[^a-z0-9_]*' "
    "AND instr(provider, char(0)) = 0 "
    "AND length(model_id) > 0 AND model_id = trim(model_id, char(32,133,160,5760,8192,8193,8194,8195,8196,8197,8198,8199,8200,8201,8202,8232,8233,8239,8287,12288)) "
    "AND model_id NOT GLOB ('*[' || char(1) || '-' || char(31) || char(127) || ']*') "
    "AND instr(model_id, char(0)) = 0 "
    "AND endpoint_id = provider || '-' || model_id";
inline InventoryFault storage(InventoryStage stage, int code) {
    auto status = settings::detail::sqlite_failure(code);
    return {stage, status.code, status.sqlite_code};
}
// The repository's persisted identity/schema contract, not image admission.
// All required columns use the same .def as the actual row reader.
inline std::optional<InventoryFault> schema(sqlite3* db) {
    auto invalid = InventoryFault{InventoryStage::schema, settings::Code::invalid, 0};
    auto failure = [db] { return storage(InventoryStage::schema, sqlite3_extended_errcode(db)); };
    std::set<std::string, std::less<>> names;
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, "PRAGMA table_info('llm_endpoints')", -1, &raw, nullptr);
    sqlite::Statement columns(raw);
    if (code != SQLITE_OK)
        return failure();
    for (;;) {
        code = sqlite3_step(columns.get());
        if (code != SQLITE_ROW)
            break;
        auto name = sqlite::column_text(columns.get(), 1);
        if (!name.valid || !name.value || !names.insert(std::exchange(*name.value, {})).second)
            return invalid;
    }
    if (code != SQLITE_DONE)
        return failure();
    if (names.contains("api_mode") || names.contains("supports_reasoning"))
        return invalid;
#define PAL_ENDPOINT_TEXT(field)                                                                   \
    if (!names.contains(#field))                                                                   \
        return invalid;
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
    if (!names.contains("created_at") || !names.contains("updated_at"))
        return invalid;
    columns.reset();
    raw = nullptr;
    code = sqlite3_prepare_v2(
        db, "SELECT sql FROM sqlite_master WHERE type='table' AND name='llm_endpoints'", -1, &raw,
        nullptr);
    sqlite::Statement definition(raw);
    if (code != SQLITE_OK)
        return failure();
    if (code = sqlite3_step(definition.get()); code != SQLITE_ROW)
        return code == SQLITE_DONE ? invalid : failure();
    auto ddl = sqlite::column_text(definition.get(), 0);
    // Keep the exact durable schema identity constraint in sync with the
    // legacy migration. This validates the storage schema, not provider policy.

    if (!ddl.valid || !ddl.value || ddl.value->find(identity_check) == ddl.value->npos ||
        ddl.value->find("gemini_interactions") == ddl.value->npos)
        return invalid;
    definition.reset();

    raw = nullptr;
    code = sqlite3_prepare_v2(
        db, "SELECT name FROM pragma_index_list('llm_endpoints') WHERE \"unique\"=1 AND partial=0",
        -1, &raw, nullptr);
    sqlite::Statement indexes(raw);
    if (code != SQLITE_OK)
        return failure();
    for (;;) {
        code = sqlite3_step(indexes.get());
        if (code != SQLITE_ROW)
            break;
        auto name = sqlite::column_text(indexes.get(), 0);
        if (!name.valid || !name.value)
            return invalid;
        raw = nullptr;
        auto prepared = sqlite3_prepare_v2(
            db, "SELECT name FROM pragma_index_info(?1) ORDER BY seqno", -1, &raw, nullptr);
        sqlite::Statement index(raw);
        if (prepared != SQLITE_OK)
            return failure();
        if (prepared = sqlite::bind_text(index.get(), 1, *name.value); prepared != SQLITE_OK)
            return storage(InventoryStage::schema, prepared);
        std::vector<std::string> fields;
        for (;;) {
            prepared = sqlite3_step(index.get());
            if (prepared != SQLITE_ROW)
                break;
            auto field = sqlite::column_text(index.get(), 0);
            if (!field.valid)
                return invalid;
            fields.push_back(field.value.value_or(""));
        }
        if (prepared != SQLITE_DONE)
            return failure();
        if (fields == std::vector<std::string>{"provider", "model_id"})
            return {};
    }
    if (code != SQLITE_DONE)
        return failure();
    return invalid;
}
}

// Caller owns the transaction (read or explicit cold administrative write).
inline InventoryOutcome read_inventory(sqlite3* db, bool all) {
    using Stage = InventoryStage;
    if (!db)
        return InventoryFault{Stage::open, settings::Code::unavailable};
    if (auto error = inventory_detail::schema(db))
        return *error;
    auto catalogue = read_catalog(db, {false});
    if (!catalogue)
        return InventoryFault{Stage::catalogue, catalogue.code, catalogue.sqlite_code};
    std::vector<Row> rows;
    // Validate all rows including disabled rows. The native declaration
    // contract is data-only; this does not claim that any endpoint is usable.
    for (auto row : transfer::Drain{transfer::move(catalogue).rows}) {
        auto decoded = decode_declaration(transfer::move(row));
        auto* declaration = std::get_if<Declaration>(&decoded);
        if (!declaration)
            return InventoryFault{Stage::catalogue, settings::Code::invalid};
        if (all || declaration->persisted.enabled)
            rows.push_back(std::get<Declaration>(transfer::move(decoded)).persisted);
    }
    auto active = settings::read_persisted(db, {{settings::Kind::active, ""}});
    if (!active)
        return InventoryFault{Stage::active, active.code, active.sqlite_code};
    PersistedInventory result{settings::detail::normalized_active(transfer::move(active).value),
                              transfer::move(rows)};
    if (result.active && !ir::valid_utf8(*result.active))
        return InventoryFault{Stage::active, settings::Code::invalid};
    return result;
}

// One read transaction covers schema, all endpoint declarations and active
// selection. This never provisions, repairs, loads SOs or contacts a provider.
inline InventoryOutcome inspect_persisted(std::string path, bool all) {
    using Stage = InventoryStage;
    if (path.empty() || path.find('\0') != path.npos)
        return InventoryFault{Stage::open, settings::Code::invalid};
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return inventory_detail::storage(Stage::open, code);
    if (code = sqlite3_busy_timeout(db.get(), 5000); code != SQLITE_OK)
        return inventory_detail::storage(Stage::open, code);
    if (code = sqlite3_exec(db.get(), "BEGIN", nullptr, nullptr, nullptr); code != SQLITE_OK)
        return inventory_detail::storage(Stage::begin, sqlite3_extended_errcode(db.get()));
    auto result = read_inventory(raw, all);
    if (std::holds_alternative<InventoryFault>(result))
        return result;
    if (code = sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr); code != SQLITE_OK)
        return inventory_detail::storage(Stage::finish, sqlite3_extended_errcode(db.get()));
    return result;
}
}
