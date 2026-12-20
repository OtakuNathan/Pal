#pragma once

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
    auto unique = [](Json const& list, std::size_t bound) {
        std::set<std::string> keys;
        if (!list.is_array() || list.size() > bound)
            return false;
        for (auto const& name : list) {
            if (!name.is_string())
                return false;
            auto const& value = name.get_ref<std::string const&>();
            if (value.empty() || value.size() > 192 || value.find_first_of("=\r\n") != value.npos ||
                value.find('\0') != value.npos || !keys.insert(value).second)
                return false;
        }
        return true;
    };
    auto& ids = selection.at("endpoints");
    if (!unique(ids, 64) || ids.empty())
        return {};
    if (!selection.contains("environment"))
        selection["environment"] = Json::array();
    if (!unique(selection["environment"], 64))
        return {};
    sqlite3* raw{};
    auto rc = sqlite3_open_v2((root + "/pal.sqlite3").c_str(), &raw,
                              SQLITE_OPEN_READONLY | SQLITE_OPEN_NOFOLLOW, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> db(raw, sqlite3_close_v2);
    if (rc || sqlite3_exec(db.get(), "PRAGMA trusted_schema=OFF; BEGIN", nullptr, nullptr, nullptr))
        return {};
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(nullptr, sqlite3_finalize);
    auto prepare = [&](char const* sql) noexcept {
        sqlite3_stmt* next{};
        int code = sqlite3_prepare_v2(db.get(), sql, -1, &next, nullptr);
        stmt.reset(next);
        return !code;
    };
    auto column = [&](int i) -> Json {
        if (sqlite3_column_type(stmt.get(), i) == SQLITE_INTEGER)
            return sqlite3_column_int64(stmt.get(), i);
        if (sqlite3_column_type(stmt.get(), i) != SQLITE_TEXT)
            return nullptr;
        auto* p = sqlite3_column_text(stmt.get(), i);
        if (!p)
            return nullptr;
        std::string value(reinterpret_cast<char const*>(p), sqlite3_column_bytes(stmt.get(), i));
        return utf8::valid_utf8(value) && value.find('\0') == value.npos ? Json(std::move(value))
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
    for (auto const& item : ids) {
        auto const& id = item.get_ref<std::string const&>();
        if (sqlite3_bind_text(stmt.get(), 1, id.c_str(), -1, SQLITE_TRANSIENT) ||
            sqlite3_step(stmt.get()) != SQLITE_ROW)
            return {};
        Json row = Json::object();
        for (int i = 0; i < sqlite3_column_count(stmt.get()); ++i)
            row[sqlite3_column_name(stmt.get(), i)] = column(i);
        if (sqlite3_step(stmt.get()) != SQLITE_DONE || sqlite3_reset(stmt.get()))
            return {};
        rows.push_back(std::move(row));
        allowed.insert("think_level:" + id);
    }
    if (!prepare("SELECT setting_value FROM pal_runtime_settings WHERE setting_key=?"))
        return {};
    Json settings = Json::object();
    for (auto const& key : allowed) {
        if (sqlite3_bind_text(stmt.get(), 1, key.c_str(), -1, SQLITE_TRANSIENT))
            return {};
        rc = sqlite3_step(stmt.get());
        if (rc == SQLITE_ROW) {
            auto value = column(0);
            if (!value.is_string())
                return {};
            if (key != "active_llm_endpoint_id" || std::ranges::find(ids, value) != ids.end())
                settings[key] = std::move(value);
            rc = sqlite3_step(stmt.get());
        }
        if (rc != SQLITE_DONE || sqlite3_reset(stmt.get()))
            return {};
    }
    for (auto const& key : selection["environment"])
        if (!std::ranges::any_of(rows,
                                 [&](Json const& row) { return row["credential_ref"] == key; }))
            return {};
    auto result = Json{{"rows", std::move(rows)},
                       {"settings", std::move(settings)},
                       {"environment", selection["environment"]}};
    if (result.dump().size() > 768 * 1024)
        return {};
    return result;
}
}
