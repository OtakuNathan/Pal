#pragma once

#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include "pal_native/read_range.hpp"
#include "sidecar_session.hpp"
#include <sqlite3.h>
#include "pal_native/utf8_validate.hpp"
#include <cstdlib>

namespace pal::native_v1::bootstrap::sidecar_host {
// Cold, host-selected input for the trusted access adapter. Never expose
// the resident connection or arbitrary settings to a task/plugin process.
inline std::optional<Json> model_rows(std::string root, Json selection) noexcept {
    if (!selection.is_object() || !selection.contains("endpoints") || selection.size() > 2 ||
        (selection.size() == 2 && !selection.contains("environment")))
        return {};
    auto unique = [](Json const* list, std::size_t bound) {
        std::set<std::string> keys;
        if (!list->is_array() || list->size() > bound)
            return false;
        for (auto name = list->cbegin(); name != list->cend(); ++name) {
            auto* value = name->get_ptr<std::string const*>();
            if (!value || value->empty() || value->size() > 192 ||
                value->find_first_of("=\r\n") != value->npos || value->find('\0') != value->npos ||
                !keys.insert(*value).second)
                return false;
        }
        return true;
    };
    // ordered_json stores fields contiguously. Do not append a default to
    // selection while its endpoints are being inspected.
    auto ids = std::exchange(selection.at("endpoints"), {});
    auto environment = selection.contains("environment")
                           ? std::exchange(selection.at("environment"), {})
                           : Json::array();
    if (!unique(&ids, 64) || ids.empty() || !unique(&environment, 64))
        return {};
    sqlite3* raw{};
    auto rc = sqlite3_open_v2((root + "/pal.sqlite3").c_str(), &raw,
                              SQLITE_OPEN_READONLY | SQLITE_OPEN_NOFOLLOW, nullptr);
    sqlite::Database db(raw);
    if (rc || sqlite3_exec(db.get(), "PRAGMA trusted_schema=OFF; BEGIN", nullptr, nullptr, nullptr))
        return {};
    sqlite::Statement stmt;
    auto prepare = [db = db.get(), stmt = &stmt](char const* sql) noexcept {
        sqlite3_stmt* next{};
        int code = sqlite3_prepare_v2(db, sql, -1, &next, nullptr);
        stmt->reset(next);
        return !code;
    };
    auto column = [](sqlite3_stmt* stmt, int i) -> Json {
        if (sqlite3_column_type(stmt, i) == SQLITE_INTEGER)
            return sqlite3_column_int64(stmt, i);
        if (sqlite3_column_type(stmt, i) != SQLITE_TEXT)
            return nullptr;
        auto* p = sqlite3_column_text(stmt, i);
        if (!p)
            return nullptr;
        auto length = sqlite3_column_bytes(stmt, i);
        if (length < 0)
            return nullptr;
        std::string value(p, p + length);
        return utf8::valid_utf8(value) && value.find('\0') == value.npos
                   ? Json(transfer::move(value))
                   : Json(nullptr);
    };
    if (!prepare(
            "SELECT endpoint_id,provider,model_id,display_name,wire_shape,transport,base_url,auth_kind,credential_ref,"
            "context_window,max_output_tokens,thinking_levels_blob,default_thinking_level,supports_tools,supports_streaming,"
            "supports_vision,input_modalities_blob,output_modalities_blob,priority,enabled,capabilities_blob "
            "FROM llm_endpoints WHERE enabled=1 AND endpoint_id=? AND transport='http' AND auth_kind IN ('api_key_ref','local_provider_auth')"))
        return {};
    Json rows = Json::array();
    std::set<std::string> allowed{"active_llm_endpoint_id"};
    for (auto item = ids.cbegin(); item != ids.cend(); ++item) {
        auto* id = item->get_ptr<std::string const*>();
        if (sqlite::bind_text(stmt.get(), 1, *id) || sqlite3_step(stmt.get()) != SQLITE_ROW)
            return {};
        Json row = Json::object();
        for (int i = 0; i < sqlite3_column_count(stmt.get()); ++i) {
            auto* key = sqlite3_column_name(stmt.get(), i);
            if (!key)
                return {};
            wire_json::put(&row, key, column(stmt.get(), i));
        }
        if (sqlite3_step(stmt.get()) != SQLITE_DONE || sqlite3_reset(stmt.get()))
            return {};
        rows.push_back(transfer::move(row));
        allowed.insert("think_level:" + *id);
    }
    if (!prepare("SELECT setting_value FROM pal_runtime_settings WHERE setting_key=?"))
        return {};
    Json settings = Json::object();
    for (auto key = allowed.cbegin(); key != allowed.cend(); ++key) {
        if (sqlite::bind_text(stmt.get(), 1, *key))
            return {};
        rc = sqlite3_step(stmt.get());
        if (rc == SQLITE_ROW) {
            auto value = column(stmt.get(), 0);
            if (!value.is_string())
                return {};
            if (*key != "active_llm_endpoint_id" || std::ranges::find(ids, value) != ids.end())
                wire_json::put(&settings, *key, transfer::move(value));
            rc = sqlite3_step(stmt.get());
        }
        if (rc != SQLITE_DONE || sqlite3_reset(stmt.get()))
            return {};
    }
    for (auto key = environment.cbegin(); key != environment.cend(); ++key)
        if (!read_range::any(rows.cbegin(), rows.cend(), [ref = &*key](Json const* row) {
                return (*row)["credential_ref"] == *ref;
            }))
            return {};
    auto result = Json{{"rows", transfer::move(rows)},
                       {"settings", transfer::move(settings)},
                       {"environment", transfer::move(environment)}};
    if (result.dump().size() > 768 * 1024)
        return {};
    return result;
}
}
