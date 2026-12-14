#pragma once
#include "sqlite_changes.hpp"
namespace pal::native_v1::memory::changes {
inline Json configuration(bootstrap::ReviewEmbeddingConfiguration settings,
                          vectors::Identity const& id) noexcept {
    Json common = {{"provider_id", id.provider},
                   {"model_name", id.model},
                   {"model_revision", id.revision ? Json(*id.revision) : Json(nullptr)},
                   {"text_processing_version", id.processing}};
    auto endpoint = [&](std::string label, std::string url, double timeout) {
        auto parameters = common;
        parameters["transport"] = "http";
        parameters["provider_id"] = std::move(label);
        parameters["base_url"] = std::move(url);
        parameters["timeout_seconds"] = timeout;
        parameters["keep_alive"] =
            settings.keep_alive.empty() ? Json(nullptr) : Json(settings.keep_alive);
        return Json{{"kind", "ollama"}, {"parameters", std::move(parameters)}};
    };
    auto local = embedding_identity::detail::normalize_url(
        settings.local_url.empty() ? "http://127.0.0.1:11434" : settings.local_url);
    Json providers = Json::array();
    std::set<std::string> seen;
    for (auto& raw : settings.remote_urls) {
        auto url = embedding_identity::detail::normalize_url(std::move(raw));
        if (url.empty() || !seen.insert(url).second)
            continue;
        providers.push_back(
            endpoint("ollama_remote_embedding_" + std::to_string(providers.size() + 1),
                     std::move(url), settings.remote_timeout));
    }
    auto last = endpoint(id.provider, std::move(local), settings.local_timeout);
    if (providers.empty())
        return last;
    providers.push_back(std::move(last));
    common["transport"] = "ollama-fallback";
    common["retry_cooldown_seconds"] = settings.cooldown;
    return Json{{"kind", "ollama_fallback"},
                {"parameters", std::move(common)},
                {"providers", std::move(providers)}};
}
inline bool seed_local(sqlite3* data, bootstrap::ReviewProviderSelection input,
                       vectors::Identity const& id) noexcept {
    auto local =
        one(data, "SELECT profile_json FROM memory_embedding_space WHERE singleton=?1", "1");
    auto expected = indexing::profile(id);
    if (!local || (!local->is_null() && nlohmann::json(*local) != nlohmann::json(expected)))
        return false;
    if (local->is_null()) {
        auto present = one(
            data,
            "SELECT 'true' WHERE ?1 IS NOT NULL AND (EXISTS(SELECT 1 FROM memory_embeddings) OR EXISTS(SELECT 1 FROM memory_embedding_vec))",
            input.generation);
        if (!present || !present->is_null() ||
            !execute(data, "INSERT INTO memory_embedding_space VALUES(1,?1,NULL)",
                     {expected.dump()}))
            return false;
        sqlite3_stmt* raw = nullptr;
        auto code = sqlite3_prepare_v2(
            data,
            "SELECT document_id,search_text FROM memory_document_projection ORDER BY document_id",
            -1, &raw, nullptr);
        sqlite::Statement statement(raw);
        if (code != SQLITE_OK)
            return false;
        while ((code = sqlite3_step(raw)) == SQLITE_ROW) {
            auto ref = l3_inventory::detail::text_column(raw, 0),
                 text = l3_inventory::detail::text_column(raw, 1);
            if (!ref || !text || !queue(data, std::move(*ref), std::move(*text), id))
                return false;
        }
        if (code != SQLITE_DONE)
            return false;
    }
    auto value = configuration(input.embedding, id);
    return !ir::validate_wire_json(value) &&
           execute(data, "INSERT OR REPLACE INTO memory_embedding_configuration VALUES(1,?1)",
                   {value.dump()});
}
inline bool seed_space(sqlite3* data, sqlite3* catalog, bootstrap::ReviewProviderSelection input,
                       vectors::Identity const& id, bool& claim) noexcept {
    auto published =
        one(catalog, "SELECT profile_json FROM generation_bindings WHERE generation_id=?1",
            input.generation);
    if (!published || !published->is_object())
        return false;
    claim = published->empty();
    if (!claim && nlohmann::json(*published) != nlohmann::json(indexing::profile(id)))
        return false;
    return seed_local(data, std::move(input), id);
}
}
