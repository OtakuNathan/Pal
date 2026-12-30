#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "sqlite_offline.hpp"
#include "sqlite_revision.hpp"
#include "pal_native/text_trim.hpp"
namespace pal::native_v1::memory::offline {
inline bool lexical_hit(sqlite3* data, Json const* terms, std::string ref, int limit) noexcept {
    std::string query;
    for (size_t i = 0; i < std::min<size_t>(terms->size(), 24); ++i) {
        auto const* term = &(*terms)[i];
        if (!term->is_string())
            return false;
        if (*term == "")
            continue;
        if (!query.empty())
            query += " OR ";
        query += '"';
        for (char c : term->get_ref<std::string const&>()) {
            if (c == '"')
                query += '"';
            query += c;
        }
        query += '"';
    }
    if (query.empty())
        return false;
    sqlite3_stmt* raw = nullptr;
    int rc = sqlite3_prepare_v2(
        data,
        "SELECT document_id FROM memories_fts WHERE memories_fts MATCH ?1 ORDER BY bm25(memories_fts) LIMIT ?2",
        -1, &raw, nullptr);
    sqlite::Statement rows(raw);
    if (rc != SQLITE_OK || sqlite::bind_text(raw, 1, query) != SQLITE_OK ||
        sqlite3_bind_int(raw, 2, limit) != SQLITE_OK)
        return false;
    for (;;) {
        rc = sqlite3_step(raw);
        if (rc != SQLITE_ROW)
            break;
        auto hit = db::text_column(raw, 0);
        if (!hit)
            return false;
        if (*hit == ref)
            return true;
    }
    return false;
}
inline bool ready(sqlite3* data, std::string ref, std::string hash, vectors::Identity const* id,
                  size_t dimension) noexcept {
    auto table = vectors::table_name(*id, dimension);
    if (!table || !dimension)
        return false;
    auto sql =
        std::string(
            R"(SELECT e.embedding_id,e.index_status,e.source_text_hash,e.provider_id,e.model_name,
 e.model_revision,e.text_processing_version,v.vector_blob,v.dimension,
 EXISTS(SELECT 1 FROM )") +
        *table + R"( WHERE rowid=v.rowid)
 FROM memory_embeddings e LEFT JOIN memory_embedding_vec v USING(embedding_id) WHERE e.document_id=?1)";
    sqlite3_stmt* raw = nullptr;
    auto rc = sqlite3_prepare_v2(data, sql.c_str(), -1, &raw, nullptr);
    sqlite::Statement rows(raw);
    if (rc != SQLITE_OK || sqlite::bind_text(raw, 1, ref) != SQLITE_OK)
        return false;
    bool primary = false;
    for (;;) {
        rc = sqlite3_step(raw);
        if (rc != SQLITE_ROW)
            break;
        auto revision = sqlite::column_text(raw, 5);
        if (db::text_column(raw, 1) != "ready" || db::text_column(raw, 2) != hash ||
            db::text_column(raw, 3) != id->provider || db::text_column(raw, 4) != id->model ||
            !revision.valid || revision.value != id->revision ||
            db::text_column(raw, 6) != id->processing ||
            sqlite3_column_int64(raw, 8) != static_cast<sqlite3_int64>(dimension) ||
            sqlite3_column_int(raw, 9) != 1)
            return false;
        auto blob = static_cast<unsigned char const*>(sqlite3_column_blob(raw, 7));
        auto length = sqlite3_column_bytes(raw, 7);
        if (!blob || length <= 0)
            return false;
        auto values = Json::parse(blob, blob + length, nullptr, false);
        if (!values.is_array() || values.size() != dimension)
            return false;
        for (auto value = values.cbegin(); value != values.cend(); ++value)
            if (!value->is_number() || !std::isfinite(value->get<double>()))
                return false;
        if (db::text_column(raw, 0) == ref + ":primary")
            primary = true;
    }
    return primary && rc == SQLITE_DONE;
}
inline CandidateReceipt check(Selection input, CandidateAudit audit) noexcept {
    auto mode = audit.operation;
    if (mode == PrivateCheck::purge_preview) {
        bool purged =
            input.generation == "preview" &&
            workspace(input, true, [input = &input](sqlite3* data, sqlite3* catalog) {
                auto deleted = one(
                    catalog,
                    "SELECT json_group_array(document_id) FROM deleted_memories WHERE ?1 IS NOT NULL",
                    input->generation);
                if (!deleted || !deleted->is_array())
                    return false;
                for (auto item = (*deleted).begin(); item != (*deleted).end(); ++item) {
                    if (!item->is_string())
                        return false;
                    auto ref = item->get<std::string>();
                    if ((ref.starts_with("case:") || ref.starts_with("fact:")) &&
                        !changes::erase(data, transfer::move(ref)))
                        return false;
                }
                return true;
            });
        return {purged, {}, purged ? "" : "Dreaming preview deletion cleanup failed"};
    }
    if (mode == PrivateCheck::bind_space) {
        bool bound =
            candidate(input, true, [input = &input](sqlite3* data, sqlite3*, vectors::Identity id) {
                return changes::seed_local(data, *input, &id);
            });
        return {bound, {}, bound ? "" : "Dreaming private embedding identity unavailable"};
    }
    bool write = mode == PrivateCheck::queue_missing;
    auto docs = Json::object();
    std::string error = "Dreaming candidate workspace unavailable";
    bool ok = workspace(
        input, write,
        [input = &input, docs = &docs, error = &error, write, mode](sqlite3* data, sqlite3* catalog,
                                                                    CandidateAudit audit) {
            auto selected = one(
                data,
                "SELECT json_group_array(document_id) FROM (SELECT document_id FROM memory_document_projection WHERE ?1 IS NOT NULL ORDER BY document_id)",
                input->generation);
            if (!selected || !selected->is_array() || selected->size() > INT_MAX)
                return false;
            auto texts = Json::array();
            error->assign("candidate coverage or deletion validation failed");
            for (auto item = (*selected).cbegin(); item != (*selected).cend(); ++item) {
                if (!item->is_string())
                    return false;
                auto ref = item->get<std::string>();
                auto deleted =
                    one(catalog, "SELECT 'true' FROM deleted_memories WHERE document_id=?1", ref);
                if (!deleted || !deleted->is_null())
                    return false;
                auto doc = documents::document(data, ref, input->generation);
                if (!doc || !doc->is_object() || !(*doc)["search_text"].is_string() ||
                    docs->contains(ref))
                    return false;
                texts.push_back((*doc)["search_text"]);
                wire_json::put(docs, ref, *transfer::move(doc));
            }
            if (mode == PrivateCheck::read)
                return true;
            std::set<std::string> expected(audit.expected.begin(), audit.expected.end());
            if (expected.size() != docs->size())
                return false;
            for (auto ref = expected.cbegin(); ref != expected.cend(); ++ref)
                if (!docs->contains(*ref))
                    return false;
            error->assign("candidate embedding profile mismatch");
            auto id =
                embedding_identity::from_configuration(vectors::configuration(input->embedding));
            if (!id)
                return false;
            auto space = vectors::local_space(data, *id);
            if (!space || !space->available)
                return false;
            if (write) {
                error->assign("candidate embedding queue unavailable");
                for (auto [ref, doc] : docs->items()) {
                    auto text = doc["search_text"].get<std::string>();
                    auto hash = changes::hash(text);
                    auto existing = one(
                        data,
                        "SELECT json_quote(source_text_hash) FROM memory_embeddings WHERE embedding_id=?1",
                        ref + ":primary");
                    if (!hash || !existing)
                        return false;
                    if (*existing != *hash && !changes::queue(data, ref, text, &*id))
                        return false;
                }
                return true;
            }
            if (mode != PrivateCheck::verify || !vectors::load(data))
                return false;
            error->assign("candidate tokenization failed");
            auto tokens =
                search_terms::terms(transfer::move(texts), transfer::move(audit).tokenize);
            if (!tokens || tokens->size() != docs->size())
                return false;
            size_t i = 0;
            for (auto [ref, doc] : docs->items()) {
                auto raw = doc["search_text"].get<std::string>();
                error->assign("candidate contains an invalid document");
                if (text::strip(doc["summary"].get<std::string>()).empty() ||
                    text::strip(raw).empty())
                    return false;
                auto hash = changes::hash(raw);
                error->assign("candidate vector does not match its document or embedding profile");
                if (!hash || !ready(data, ref, *hash, &*id, space->dimension))
                    return false;
                error->assign("candidate lexical retrieval failed");
                if (!lexical_hit(data, &((*tokens)[i++]), ref,
                                 std::max(12, static_cast<int>(docs->size()))))
                    return false;
            }
            error->assign("candidate integrity check failed");
            auto integrity = one(
                data,
                "SELECT json_quote(integrity_check) FROM pragma_integrity_check WHERE ?1 IS NOT NULL",
                input->generation);
            return integrity && *integrity == "ok";
        },
        transfer::move(audit));
    if (!ok)
        return {false, {}, transfer::move(error)};
    return {true, mode == PrivateCheck::read ? docs.dump() : std::string{}, {}};
}
}
