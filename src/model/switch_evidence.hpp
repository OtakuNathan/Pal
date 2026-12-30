#pragma once
#include "endpoint_policy_inventory.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include <filesystem>
#include <map>

namespace pal::native_v1::model::switch_evidence {
using Edges = std::map<std::string, std::vector<replay::ReplayEdge>, std::less<>>;

// Same flat, sorted ASCII JSON as compatibility_probe.endpoints(). Use the
// admitted row, never a newer declaration fetched during a refresh.
inline std::optional<std::string> fingerprint(endpoints::Row const* row, std::string created) {
    ir::Json fields{{"auth_kind", row->auth_kind},
                    {"base_url", row->base_url},
                    {"capabilities_blob", row->capabilities_blob},
                    {"created_at", transfer::move(created)},
                    {"credential_ref", row->credential_ref},
                    {"endpoint_id", row->endpoint_id},
                    {"model_id", row->model_id},
                    {"provider", row->provider},
                    {"supports_tools", int(row->supports_tools)},
                    {"thinking_levels_blob", row->thinking_levels_blob},
                    {"transport", row->transport},
                    {"wire_shape", row->wire_shape}};
    std::string encoded = "{";
    for (auto item = fields.cbegin(); item != fields.cend(); ++item) {
        if (encoded.size() > 1)
            encoded.append(", ");
        encoded.append("\"").append(item.key()).append("\": ").append(item->dump(-1, ' ', true));
    }
    encoded.push_back('}');
    return endpoint_policy::sha256(encoded);
}
inline std::optional<std::string> created_at(sqlite3* db, std::string_view endpoint) {
    sqlite3_stmt* raw = nullptr;
    auto rc = sqlite3_prepare_v2(
        db, "SELECT created_at FROM llm_endpoints WHERE enabled=1 AND endpoint_id=?", -1, &raw,
        nullptr);
    sqlite::Statement stmt(raw);
    if (rc != SQLITE_OK || sqlite::bind_text(raw, 1, endpoint) != SQLITE_OK ||
        sqlite3_step(raw) != SQLITE_ROW)
        return {};
    return sqlite::column_text(raw, 0).value;
}
inline bool eligible(endpoints::Row const* row) {
    return row->enabled && row->wire_shape == "openai_response" && row->transport == "http" &&
           row->auth_kind == "api_key_ref" && !row->credential_ref.empty();
}
inline bool verified(ir::Json const* receipt) {
    if (!receipt->contains("status") || receipt->at("status") != "supported" ||
        !receipt->contains("recorded_at") || !receipt->at("recorded_at").is_string())
        return false;
    auto source = receipt->find("evidence");
    if (source == receipt->end())
        return false;
    if (*source == "user" || *source == "provider")
        return true;
    return *source == "probe" && receipt->contains("stage") && receipt->at("stage") == "target" &&
           receipt->contains("reason") && receipt->at("reason") == "ticket_verified";
}
inline std::optional<Edges> load(sqlite3* settings, HostEndpointPolicyInventory const* inventory) {
    Edges result;
    auto file = settings ? sqlite3_db_filename(settings, "main") : nullptr;
    if (!file || !*file || !(*inventory))
        return result;
    auto path =
        std::filesystem::path(file).parent_path() / "data" / "llm" / "compatibility.sqlite3";
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        if (ec)
            return {};
        return result;
    }
    sqlite3* db = nullptr;
    auto rc = sqlite3_open_v2(path.string().c_str(), &db,
                              SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
    sqlite::Database owned(db);
    if (rc != SQLITE_OK)
        return {};
    std::map<std::string, std::size_t> known;
    for (auto item = inventory->rows.cbegin(); item != inventory->rows.cend(); ++item) {
        auto row = &item->declaration.persisted;
        if (!eligible(row))
            continue;
        auto created = created_at(settings, row->endpoint_id);
        if (!created)
            return {};
        auto hash = fingerprint(row, *transfer::move(created));
        if (!hash)
            return {};
        known.emplace(*transfer::move(hash),
                      static_cast<std::size_t>(item - inventory->rows.cbegin()));
    }
    sqlite3_stmt* raw = nullptr;
    rc = sqlite3_prepare_v2(
        db,
        "SELECT source,target,capability,receipt,EXISTS ("
        " SELECT 1 FROM replay_v1 AS c WHERE c.source=e.source AND c.target=e.target AND c.capability='cache_observation'"
        ") FROM replay_v1 AS e WHERE capability IN ('history','reasoning','compaction') ORDER BY target,source,capability",
        -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if (rc != SQLITE_OK)
        return {};
    for (;;) {
        rc = sqlite3_step(raw);
        if (rc != SQLITE_ROW)
            break;
        auto a = sqlite::column_text(raw, 0), b = sqlite::column_text(raw, 1),
             cap = sqlite::column_text(raw, 2), data = sqlite::column_text(raw, 3);
        if (!a.value || !b.value || !cap.value || !data.value)
            return {};
        auto from = known.find(*a.value), to = known.find(*b.value);
        if (from == known.end() || to == known.end() || from == to)
            continue;
        auto const* source = &inventory->rows[from->second];
        auto row = &source->declaration.persisted;
        auto const* target = &inventory->rows[to->second].declaration.persisted;
        auto parsed = ir::parse_json(*data.value);
        auto receipt = std::get_if<ir::Json>(&parsed);
        if (!receipt || !receipt->is_object())
            return {};
        auto* edges = &result[target->endpoint_id];
        if (edges->empty() || edges->back().source.endpoint != row->endpoint_id)
            edges->push_back({{row->wire_shape, row->endpoint_id, row->model_id},
                              source->replay_origin,
                              false,
                              false,
                              false,
                              source->policy.value.route.compact == "openai_responses",
                              sqlite3_column_int(raw, 4) != 0});
        auto* edge = &edges->back();
        if (*cap.value == "history")
            edge->history = verified(receipt);
        else if (*cap.value == "reasoning")
            edge->reasoning = verified(receipt);
        else if (*cap.value == "compaction")
            edge->compaction = verified(receipt);
    }
    if (rc != SQLITE_DONE)
        return {};
    return result;
}
}
