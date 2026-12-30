#pragma once
#include "../include/pal_native/interop/octets/character.hpp"
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "sqlite_changes.hpp"
namespace pal::native_v1::memory::changes {
inline bool withdraw(sqlite3* data, std::string ref) noexcept {
    auto tables = one(
        data,
        "SELECT json_group_array(name) FROM sqlite_master WHERE type='table' AND name GLOB 'memory_vec_idx_*' AND sql LIKE '%USING vec0%' AND EXISTS(SELECT 1 FROM memory_embedding_vec WHERE embedding_id IN(SELECT embedding_id FROM memory_embeddings WHERE document_id=?1))",
        ref);
    if (!tables || !tables->is_array())
        return false;
    if (!tables->empty() && !vectors::load(data))
        return false;
    for (auto item = (*tables).begin(); item != (*tables).end(); ++item) {
        if (!item->is_string())
            return false;
        auto name = item->get<std::string>();
        if (!name.starts_with("memory_vec_idx_") ||
            name.find_first_not_of("0123456789abcdef_", 15) != name.npos)
            return false;
        if (!execute(
                data,
                "DELETE FROM " + name +
                    " WHERE rowid IN (SELECT rowid FROM memory_embedding_vec WHERE embedding_id IN (SELECT embedding_id FROM memory_embeddings WHERE document_id=?1))",
                {ref}))
            return false;
    }
    return execute(data, "DELETE FROM memories_fts WHERE document_id=?1", {ref});
}
inline bool erase(sqlite3* data, std::string ref) noexcept {
    if (!(ref.starts_with("case:") || ref.starts_with("fact:")) || ref.size() <= 5 ||
        !withdraw(data, ref))
        return false;
    for (
        auto sql :
        {"DELETE FROM memory_embedding_vec WHERE embedding_id IN(SELECT embedding_id FROM memory_embeddings WHERE document_id=?1)",
         "DELETE FROM memory_embeddings WHERE document_id=?1",
         "DELETE FROM memory_topics WHERE document_id=?1",
         "DELETE FROM memory_revisions WHERE document_id=?1"})
        if (!execute(data, sql, {ref}))
            return false;
    return execute(data,
                   ref.starts_with("case:") ? "DELETE FROM memory_cases WHERE case_id=?1"
                                            : "DELETE FROM memory_facts WHERE fact_id=?1",
                   {ref.substr(5)});
}
inline std::optional<Json> original(sqlite3* data, std::string ref) noexcept {
    constexpr auto sql =
        R"(SELECT json_object('embedding_id',e.embedding_id,'document_id',e.document_id,'embedding_kind',e.embedding_kind,
 'provider_id',e.provider_id,'model_name',e.model_name,'model_revision',e.model_revision,'text_processing_version',e.text_processing_version,
 'source_text_hash',e.source_text_hash,'embedding_norm',e.embedding_norm,'index_status',e.index_status,'last_error',e.last_error,
 'created_at',e.created_at,'updated_at',e.updated_at),v.vector_blob FROM memory_embeddings e LEFT JOIN memory_embedding_vec v USING(embedding_id)
 WHERE e.document_id=?1 ORDER BY e.rowid)";
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(data, sql, -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK || sqlite::bind_text(raw, 1, ref))
        return {};
    Json rows = Json::array();
    for (;;) {
        code = sqlite3_step(raw);
        if (code != SQLITE_ROW)
            break;
        auto value = l3_inventory::detail::text_column(raw, 0);
        if (!value)
            return {};
        auto metadata = Json::parse(*value, nullptr, false);
        if (!metadata.is_object() || ir::validate_wire_json(&metadata))
            return {};
        Json encoded = nullptr;
        if (sqlite3_column_type(raw, 1) != SQLITE_NULL) {
            auto* bytes = static_cast<unsigned char const*>(sqlite3_column_blob(raw, 1));
            auto size = sqlite3_column_bytes(raw, 1);
            if (!bytes || size <= 0 || size > std::numeric_limits<int>::max() / 2)
                return {};
            std::string buffer(4 * ((static_cast<std::size_t>(size) + 2) / 3) + 1, '\0');
            auto count = EVP_EncodeBlock(interop::octets(buffer.data()), bytes, size);
            if (count != int(buffer.size() - 1))
                return {};
            buffer.pop_back();
            wire_json::replace(&encoded, transfer::move(buffer));
        }
        rows.push_back(
            {{"metadata", transfer::move(metadata)}, {"vector_base64", transfer::move(encoded)}});
    }
    if (code != SQLITE_DONE)
        return {};
    return rows;
}
inline bool retire(sqlite3* data, std::string ref, Json document, std::string successor,
                   std::string_view reason) noexcept {
    auto index = original(data, ref);
    if (!index || !document["content_revision"].is_number_unsigned())
        return false;
    wire_json::put(&document, "original_index", *transfer::move(index));
    auto sql =
        ref.starts_with("case:")
            ? "UPDATE memory_cases SET lifecycle='superseded' WHERE case_id=?1 AND lifecycle='active'"
            : "UPDATE memory_facts SET lifecycle='superseded' WHERE fact_id=?1 AND lifecycle='active'";
    return execute(data, sql, {ref.substr(5)}) && sqlite3_changes(data) == 1 &&
           execute(
               data,
               "INSERT INTO memory_revisions(document_id,revision,document_json,successors_json,reason,archived) VALUES(?1,?2,?3,?4,?5,0)",
               {ref, document["content_revision"].dump(), document.dump(),
                Json::array({successor}).dump(), reason}) &&
           withdraw(data, ref) &&
           execute(data, "UPDATE memory_embeddings SET index_status='stale' WHERE document_id=?1",
                   {ref});
}
inline bool retire(sqlite3* data, std::string ref, Json document, std::string successor) noexcept {
    return retire(data, transfer::move(ref), transfer::move(document), transfer::move(successor),
                  "explicit_update");
}

inline std::optional<Json> restore(Json document) noexcept {
    auto dto = defaults(false);
    for (auto key : {"scope", "task_id", "title", "summary", "search_text", "canonical_key",
                     "topics", "payload"}) {
        if (!document.contains(key))
            return {};
        wire_json::put(&dto, key, std::exchange(document[key], {}));
    }
    wire_json::put(&dto, "kind", document["document_kind"]);
    auto* payload = &dto["payload"];
    for (auto key : star)
        if (payload->contains(key)) {
            wire_json::put(&dto, key, std::exchange((*payload)[key], {}));
            payload->erase(key);
        }
    return request(transfer::move(dto), false);
}
}
