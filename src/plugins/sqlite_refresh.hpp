#pragma once
#include "../include/pal_native/transfer.hpp"
#include "sqlite_vectors.hpp"
#include "../bootstrap/review_image.hpp"
namespace pal::native_v1::memory::indexing {
using namespace bootstrap;
namespace db = l3_inventory::detail;
using namespace index_refresh;
using Json = ir::Json;

inline bool execute(sqlite3* connection, std::string sql,
                    std::initializer_list<std::string_view> values) noexcept {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(connection, sql.c_str(), -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK)
        return false;
    int at = 1;
    for (auto value : values)
        if (sqlite::bind_text(raw, at++, value) != SQLITE_OK)
            return false;
    return sqlite3_step(raw) == SQLITE_DONE;
}
inline bool execute(sqlite3* connection, std::string sql) noexcept {
    return execute(connection, transfer::move(sql), {});
}

inline std::optional<vectors::Space> verify(sqlite3* data, sqlite3* catalog,
                                            ReviewProviderSelection input,
                                            vectors::Identity identity) noexcept {
    auto active = db::committed_binding(catalog);
    auto* current = std::get_if<l3_inventory::ProviderSnapshot>(&active);
    if (!current || current->provider != input.provider || current->generation != input.generation)
        return {};
    auto frozen = documents::one(
        catalog, "SELECT 'true' FROM memory_settings WHERE key='frozen_generation' AND value=?1",
        input.generation);
    if (!frozen || !frozen->is_null())
        return {};
    return vectors::check(data, catalog, input.generation, transfer::move(identity));
}
// The signature covers the document revision and the exact queue entry. An
// intervening retry, deletion or edit invalidates the detached HTTP result.
constexpr auto rows = R"(SELECT e.embedding_id,e.document_id,d.search_text,e.index_status,
 json_array(e.document_id,e.provider_id,e.model_name,e.model_revision,e.text_processing_version,
 e.source_text_hash,e.updated_at,e.index_status,d.content_revision,d.search_text)
 FROM memory_embeddings e JOIN (
 SELECT 'fact:'||fact_id AS ref,search_text,content_revision FROM memory_facts WHERE lifecycle='active'
 UNION ALL SELECT 'case:'||case_id,search_text,content_revision FROM memory_cases WHERE lifecycle='active'
 ) d ON d.ref=e.document_id )";
inline bool collect(sqlite3* data, sqlite3* catalog, RefreshBatch* batch) noexcept {
    auto sql =
        std::string(rows) +
        " WHERE (e.index_status IN ('pending','stale') OR (?1 AND e.index_status='failed')) ORDER BY e.updated_at,e.embedding_id LIMIT ?2";
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(data, sql.c_str(), -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK || sqlite3_bind_int(raw, 1, batch->request.retry_failed) != SQLITE_OK ||
        sqlite3_bind_int64(raw, 2, batch->request.limit) != SQLITE_OK)
        return false;
    for (;;) {
        code = sqlite3_step(raw);
        if (code != SQLITE_ROW)
            break;
        auto id = db::text_column(raw, 0), doc = db::text_column(raw, 1),
             text = db::text_column(raw, 2), status = db::text_column(raw, 3),
             sig = db::text_column(raw, 4);
        if (!id || !doc || !text || !status || !sig)
            return false;
        auto deleted = documents::one(
            catalog, "SELECT 'true' FROM deleted_memories WHERE document_id=?1", *doc);
        if (!deleted)
            return false;
        if (deleted->is_null())
            batch->rows.push_back({*transfer::move(id), *transfer::move(doc), *transfer::move(sig),
                                   *transfer::move(text), *status == "failed"});
    }
    return code == SQLITE_DONE;
}
inline std::optional<bool> matches(sqlite3* data, sqlite3* catalog, RefreshRow const* row,
                                   vectors::Identity const* id) noexcept {
    auto deleted = documents::one(
        catalog, "SELECT 'true' FROM deleted_memories WHERE document_id=?1", row->document);
    if (!deleted)
        return {};
    if (!deleted->is_null())
        return false;
    sqlite3_stmt* raw = nullptr;
    auto sql =
        std::string(rows) +
        " WHERE e.embedding_id=?1 AND e.provider_id=?2 AND e.model_name=?3 AND e.model_revision IS ?4 AND e.text_processing_version=?5";
    auto code = sqlite3_prepare_v2(data, sql.c_str(), -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK || sqlite::bind_text(raw, 1, row->id) ||
        sqlite::bind_text(raw, 2, id->provider) || sqlite::bind_text(raw, 3, id->model) ||
        sqlite::bind_optional(raw, 4, id->revision) || sqlite::bind_text(raw, 5, id->processing))
        return {};
    if (code = sqlite3_step(raw); code == SQLITE_DONE)
        return false;
    if (code != SQLITE_ROW)
        return {};
    auto sig = db::text_column(raw, 4);
    if (!sig || sqlite3_step(raw) != SQLITE_DONE)
        return {};
    return *sig == row->signature;
}
inline bool store(sqlite3* data, std::string key, vectors::Identity const* id,
                  std::vector<double> vector) noexcept {
    auto dim = std::to_string(vector.size());
    auto table = vectors::table_name(*id, vector.size());
    if (!table)
        return false;
    double square = 0;
    std::string encoded = "[";
    for (auto value : vector) {
        if (encoded.size() > 1)
            encoded += ", ";
        encoded += Json(value).dump();
        square += value * value;
    }
    encoded += "]";
    if (!execute(
            data,
            "UPDATE memory_embedding_space SET dimension=?1 WHERE singleton=1 AND dimension IS NULL",
            {dim}) ||
        !execute(data,
                 R"(INSERT INTO memory_embedding_vec(embedding_id,vector_blob,dimension,updated_at)
     VALUES(?1,CAST(?2 AS BLOB),?3,strftime('%Y-%m-%dT%H:%M:%f+00:00','now'))
     ON CONFLICT(embedding_id) DO UPDATE SET vector_blob=excluded.vector_blob,dimension=excluded.dimension,updated_at=excluded.updated_at)",
                 {key, encoded, dim}) ||
        !execute(data, "CREATE VIRTUAL TABLE IF NOT EXISTS " + *table +
                           " USING vec0(embedding float[" + dim + "])") ||
        !execute(data,
                 "DELETE FROM " + *table +
                     " WHERE rowid=(SELECT rowid FROM memory_embedding_vec WHERE embedding_id=?1)",
                 {key}) ||
        !execute(
            data,
            "INSERT INTO " + *table +
                "(rowid,embedding) SELECT rowid,?2 FROM memory_embedding_vec WHERE embedding_id=?1",
            {key, encoded}))
        return false;
    return execute(
               data,
               "UPDATE memory_embeddings SET index_status='ready',embedding_norm=?2,last_error=NULL,updated_at=strftime('%Y-%m-%dT%H:%M:%f+00:00','now') WHERE embedding_id=?1",
               {key, Json(std::sqrt(square)).dump()}) &&
           sqlite3_changes(data) == 1;
}
inline std::optional<Json> publish(sqlite3* data, sqlite3* catalog, ReviewProviderSelection input,
                                   RefreshBatch batch, RefreshVectors vectors, std::string error,
                                   bool unpublished) noexcept {
    auto id = embedding_identity::from_configuration(vectors::configuration(input.embedding));
    if (!id)
        return {};
    auto space = unpublished ? vectors::local_space(data, *id) : verify(data, catalog, input, *id);
    if (!space || !space->available || space->dimension != batch.dimension || !vectors::load(data))
        return {};
    if (error.empty()) {
        if (vectors.size() != batch.rows.size())
            return {};
        auto dimension = space->dimension;
        for (auto vector = vectors.cbegin(); vector != vectors.cend(); ++vector) {
            if (!dimension)
                dimension = vector->size();
            if (!dimension || dimension != vector->size() ||
                std::any_of(vector->begin(), vector->end(), [](double v) {
                    return !std::isfinite(v) || std::abs(v) > std::numeric_limits<float>::max();
                })) {
                error.assign(
                    "RuntimeError: Embedding response changed identity or vector dimension; migrate embedding space first");
                break;
            }
        }
    }
    unsigned refreshed = 0, retried = 0, failed = 0;
    for (std::size_t i = 0; i < batch.rows.size(); ++i) {
        auto* row = &batch.rows[i];
        retried += row->retry;
        auto current = matches(data, catalog, row, &*id);
        if (!current)
            return {};
        if (!*current)
            continue;
        if (error.empty()) {
            if (!store(data, row->id, &*id, std::exchange(vectors[i], {})))
                return {};
            ++refreshed;
        } else {
            if (!execute(
                    data,
                    "UPDATE memory_embeddings SET index_status='failed',last_error=?2,updated_at=strftime('%Y-%m-%dT%H:%M:%f+00:00','now') WHERE embedding_id=?1",
                    {row->id, error}) ||
                sqlite3_changes(data) != 1)
                return {};
            ++failed;
        }
    }
    return Json{{"refreshed", refreshed},       {"failed_retried", retried},
                {"failed_again", failed},       {"retry_failed", batch.request.retry_failed},
                {"vector_available", true},     {"vector_backend_detail", "sqlite-vec-loaded"},
                {"embedding_model", id->model}, {"embedding_provider_id", id->provider},
                {"last_embedding_error", error}};
}
inline std::optional<Json> publish(sqlite3* data, sqlite3* catalog, ReviewProviderSelection input,
                                   RefreshBatch batch, RefreshVectors vectors,
                                   std::string error) noexcept {
    return publish(data, catalog, transfer::move(input), transfer::move(batch),
                   transfer::move(vectors), transfer::move(error), false);
}

inline Json profile(vectors::Identity const* id) noexcept {
    return Json{{"provider_id", id->provider},
                {"model_name", id->model},
                {"model_revision", id->revision ? Json(*id->revision) : Json(nullptr)},
                {"text_processing_version", id->processing},
                {"configuration_fingerprint", id->fingerprint}};
}
inline std::optional<Json> report(sqlite3* data, ReviewProviderSelection input,
                                  Json state) noexcept {
    auto id = embedding_identity::from_configuration(vectors::configuration(input.embedding));
    auto sql = "SELECT CAST(COUNT(*) AS TEXT) FROM (" + std::string(rows) +
               " WHERE e.index_status IN ('pending','stale','failed') AND ?1 IS NOT NULL)";
    auto pending = documents::one(data, sql.c_str(), input.generation);
    if (!pending || !pending->is_number_unsigned() || !id)
        return {};
    return Json{{"profile", profile(&*id)},
                {"pending", *pending},
                {"refreshed", state["refreshed"]},
                {"error", state["last_embedding_error"]},
                {"read_only", false}};
}
}
