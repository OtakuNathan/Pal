#pragma once
#include "../include/pal_native/interop/sqlite/config/options.hpp"
#include "../include/pal_native/interop/posix/symbol.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "pal_native/interop/sqlite/transient.hpp"
#include "sqlite_ranking.hpp"
#include "../bootstrap/review_provider.hpp"
#include <dlfcn.h>
#include <filesystem>

namespace pal::native_v1::memory::vectors {
using Json = ir::Json;
using Identity = l3_inventory::EmbeddingIdentity;
inline config::RuntimeConfig configuration(bootstrap::ReviewEmbeddingConfiguration value) noexcept {
    config::RuntimeConfig result;
    result.embedding_ollama_model_name.assign(std::exchange(value.model, {}));
    result.embedding_model_revision.assign(std::exchange(value.revision, {}));
    result.embedding_text_processing_version.assign(std::exchange(value.processing, {}));
    result.embedding_ollama_keep_alive.assign(std::exchange(value.keep_alive, {}));
    result.embedding_ollama_local_base_url.assign(std::exchange(value.local_url, {}));
    result.embedding_ollama_remote_base_urls.assign(
        std::make_move_iterator(value.remote_urls.begin()),
        std::make_move_iterator(value.remote_urls.end()));
    result.embedding_ollama_remote_timeout_seconds = value.remote_timeout;
    result.embedding_ollama_local_timeout_seconds = value.local_timeout;
    result.embedding_ollama_fallback_cooldown_seconds = value.cooldown;
    return result;
}
struct Space {
    bool available;
    std::size_t dimension;
};
inline std::optional<Space> local_space(sqlite3* data, Identity id) noexcept {
    auto space = documents::one(
        data,
        "SELECT json_object('profile',json(profile_json),'dimension',dimension) FROM memory_embedding_space WHERE singleton=?1",
        "1");
    if (!space)
        return {};
    Json target = {{"provider_id", id.provider},
                   {"model_name", id.model},
                   {"model_revision", id.revision ? Json(*id.revision) : Json(nullptr)},
                   {"text_processing_version", id.processing},
                   {"configuration_fingerprint", id.fingerprint}};
    // Object member order is irrelevant in the two independently serialized profiles.
    if (space->is_null() || nlohmann::json((*space)["profile"]) != nlohmann::json(target))
        return Space{false, 0};
    auto* dim = &(*space)["dimension"];
    if (dim->is_null())
        return Space{true, 0};
    if (!dim->is_number_unsigned() || dim->get<std::uint64_t>() == 0 ||
        dim->get<std::uint64_t>() > std::numeric_limits<int>::max())
        return {};
    return Space{true, dim->get<std::size_t>()};
}
inline std::optional<Space> check(sqlite3* data, sqlite3* catalog, std::string generation,
                                  Identity id) noexcept {
    auto space = local_space(data, id);
    if (!space || !space->available)
        return space;
    auto published = documents::one(
        catalog, "SELECT profile_json FROM generation_bindings WHERE generation_id=?1", generation);
    auto actual = documents::one(
        data, "SELECT profile_json FROM memory_embedding_space WHERE singleton=?1", "1");
    if (!actual || !published)
        return {};
    if (nlohmann::json(*actual) != nlohmann::json(*published))
        return Space{false, 0};
    return space;
}
inline std::optional<std::string> table_name(Identity id, std::size_t dimension) noexcept {
    // SHA-1 is the legacy table naming scheme, never a trust decision.
    auto text = id.provider + '\x1f' + id.model + '\x1f' + std::to_string(dimension);
    std::array<unsigned char, EVP_MAX_MD_SIZE> bytes{};
    unsigned length = 0;
    if (EVP_Digest(text.data(), text.size(), bytes.data(), &length, EVP_sha1(), nullptr) != 1 ||
        length < 8)
        return {};
    auto name = "memory_vec_idx_" + std::to_string(dimension) + "_";
    constexpr auto hex = "0123456789abcdef";
    for (std::size_t i = 0; i < 8; ++i) {
        name += hex[bytes[i] >> 4];
        name += hex[bytes[i] & 15];
    }
    return name;
}
// Resolve only the bundled extension. Do not enable the SQL load_extension function.
inline bool load(sqlite3* data) noexcept {
    Dl_info location{};
    if (!interop::image_location(&load, &location) || !location.dli_fname)
        return false;
    auto path = std::filesystem::path(location.dli_fname).parent_path() / "vec0.so";
    struct stat info{};
    if (!path.is_absolute() || ::lstat(path.c_str(), &info) || !S_ISREG(info.st_mode))
        return false;
    int previous = 0;
    if (interop::query_loading(data, &previous) != SQLITE_OK ||
        interop::enable_loading(data, true) != SQLITE_OK)
        return false;
    auto code = sqlite3_load_extension(data, path.c_str(), "sqlite3_vec_init", nullptr);
    return interop::enable_loading(data, previous != 0) == SQLITE_OK && code == SQLITE_OK;
}
inline std::optional<ranking::Scores> nearest(sqlite3* data, Identity id, Json query,
                                              int limit) noexcept {
    if (!query.is_array() || query.empty() || limit < 1)
        return {};
    for (auto value = query.cbegin(); value != query.cend(); ++value)
        if (!value->is_number() || !std::isfinite(value->get<double>()) ||
            std::abs(value->get<double>()) > std::numeric_limits<float>::max())
            return {};
    auto table = table_name(id, query.size());
    if (!table)
        return {};
    auto exists = documents::one(
        data, "SELECT 'true' FROM sqlite_master WHERE type='table' AND name=?1", *table);
    if (!exists)
        return {};
    if (exists->is_null())
        return ranking::Scores{};
    if (!load(data))
        return {};
    // Materialize KNN first; joining metadata inside the virtual scan can
    // repeat the nearest-neighbour operation for every embedding.
    auto sql = "SELECT rowid,distance FROM " + *table +
               " WHERE embedding MATCH ?1 ORDER BY distance LIMIT ?2";
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(data, sql.c_str(), -1, &raw, nullptr);
    sqlite::Statement knn(raw);
    auto payload = query.dump();
    if (code != SQLITE_OK ||
        sqlite3_bind_text64(raw, 1, payload.data(), payload.size(), sqlite::copy_on_bind(),
                            SQLITE_UTF8) != SQLITE_OK ||
        sqlite3_bind_int(raw, 2, limit) != SQLITE_OK)
        return {};
    Json distances = Json::object();
    for (;;) {
        code = sqlite3_step(raw);
        if (code != SQLITE_ROW)
            break;
        auto distance = sqlite3_column_double(raw, 1);
        if (!std::isfinite(distance) || sqlite3_column_type(raw, 1) == SQLITE_NULL)
            return {};
        wire_json::put(&distances, std::to_string(sqlite3_column_int64(raw, 0)), distance);
    }
    if (code != SQLITE_DONE)
        return {};
    if (distances.empty())
        return ranking::Scores{};
    constexpr auto resolve = R"(SELECT e.document_id,d.value FROM json_each(?1) d
    JOIN memory_embedding_vec v ON v.rowid=CAST(d.key AS INTEGER)
    JOIN memory_embeddings e ON e.embedding_id=v.embedding_id
    WHERE e.index_status='ready' AND e.provider_id=?2 AND e.model_name=?3 AND e.model_revision IS ?4 AND e.text_processing_version=?5)";
    code = sqlite3_prepare_v2(data, resolve, -1, &raw, nullptr);
    sqlite::Statement join(raw);
    auto bind = [raw](int slot, std::string_view text) {
        return sqlite3_bind_text64(raw, slot, text.data(), text.size(), sqlite::copy_on_bind(),
                                   SQLITE_UTF8) == SQLITE_OK;
    };
    if (code != SQLITE_OK || !bind(1, distances.dump()) || !bind(2, id.provider) ||
        !bind(3, id.model) ||
        (id.revision ? !bind(4, *id.revision) : sqlite3_bind_null(raw, 4) != SQLITE_OK) ||
        !bind(5, id.processing))
        return {};
    ranking::Scores result;
    for (;;) {
        code = sqlite3_step(raw);
        if (code != SQLITE_ROW)
            break;
        auto key = l3_inventory::detail::text_column(raw, 0);
        if (!key)
            return {};
        result[*key] =
            std::max(result[*key], 1.0 / (1.0 + std::max(0.0, sqlite3_column_double(raw, 1))));
    }
    if (code != SQLITE_DONE)
        return {};
    return result;
}
}
