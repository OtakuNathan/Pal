#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/interop/sqlite/transient.hpp"
#include "../history/l3_inventory.hpp"
#include "../history/memory_recall_facet.hpp"
namespace pal::native_v1::memory::documents {
using Json = ir::Json;
// All statements below are scoped to the caller's read transaction. A row
// miss is a JSON null. A missing optional is an I/O or decoding failure.
inline std::optional<Json> one(sqlite3* database, const char* sql, std::string_view ref) noexcept {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(database, sql, -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK || sqlite3_bind_text64(raw, 1, ref.data(), ref.size(),
                                                 sqlite::copy_on_bind(), SQLITE_UTF8) != SQLITE_OK)
        return {};
    auto step = sqlite3_step(raw);
    if (step == SQLITE_DONE)
        return Json(nullptr);
    if (step != SQLITE_ROW)
        return {};
    auto text = l3_inventory::detail::text_column(raw, 0);
    if (!text || sqlite3_step(raw) != SQLITE_DONE)
        return {};
    auto value = Json::parse(*text, nullptr, false);
    if (value.is_discarded() || value.is_null() || ir::validate_wire_json(&value))
        return {};
    return value;
}
inline std::optional<Json> document(sqlite3* data, std::string_view ref,
                                    std::string generation) noexcept {
    auto is_case = ref.starts_with("case:");
    if (!is_case && !ref.starts_with("fact:"))
        return Json(nullptr);
    std::string sql = R"(SELECT json_object(
    'scope',scope,'task_id',task_id,'title',COALESCE(title,''),'summary',summary,'search_text',search_text,
    'canonical_key',canonical_key,'dedupe_fingerprint',dedupe_fingerprint,'use_count',use_count,
    'last_used_at',last_used_at,'created_at',created_at,'updated_at',updated_at,'content_revision',content_revision,)";
    sql +=
        is_case
            ? R"('payload',json_set(payload_blob,'$.situation_text',situation_text,'$.task_text',task_text,
                     '$.action_text',action_text,'$.result_text',result_text)) FROM memory_cases WHERE case_id=?1)"
            : R"('payload',json(payload_blob)) FROM memory_facts WHERE fact_id=?1)";
    sql += " AND lifecycle='active'";
    auto row = one(data, sql.c_str(), ref.substr(5));
    if (!row)
        return {};
    if (row->is_null())
        return Json(nullptr);
    if (!row->is_object() || !(*row)["payload"].is_object() || !(*row)["summary"].is_string())
        return {};
    auto topics = one(data, R"(SELECT json_group_array(trim(topic)) FROM
    (SELECT topic FROM memory_topics WHERE document_id=?1 AND length(trim(topic))>0 ORDER BY normalized_topic,topic_id))",
                      ref);
    if (!topics || !topics->is_array())
        return {};
    auto rendered = (*row)["summary"].get<std::string>();
    if (is_case) {
        for (auto key : {"situation_text", "task_text", "action_text", "result_text"}) {
            auto* value = &(*row)["payload"][key];
            if (!value->is_string())
                return {};
            if (value->get_ptr<const std::string*>()->empty())
                continue;
            std::string label(key);
            label.erase(label.size() - 5);
            label[0] -= 'a' - 'A';
            if (!rendered.empty())
                rendered += '\n';
            rendered += label + ": " + value->get<std::string>();
        }
    }
    wire_json::put(&*row, "rendered", transfer::move(rendered));
    wire_json::put(&*row, "document_id", std::string(ref));
    wire_json::put(&*row, "document_kind", is_case ? "case" : "fact");
    wire_json::put(&*row, "generation_id", transfer::move(generation));
    wire_json::put(&*row, "topics", *transfer::move(topics));
    Json complete;
    complete.swap(*row);
    return complete;
}
inline std::optional<recall::FacetReply>
exact(sqlite3* data, sqlite3* catalog, std::string generation, recall::Query query) noexcept {
    auto ref = std::exchange(query.mem_ref, {});
    if (ref.empty() || !utf8::valid_utf8(ref))
        return {};
    Json hits = Json::array();
    Json metadata = {{"retrieval_mode", "exact"}, {"mem_ref", ref}};
    auto deleted = one(catalog, "SELECT 'true' FROM deleted_memories WHERE document_id=?1", ref);
    if (!deleted)
        return {};
    if (!deleted->is_null())
        wire_json::put(&metadata, "lookup_status", "deleted");
    else if (auto row = document(data, ref, transfer::move(generation)); !row)
        return {};
    else if (!row->is_null()) {
        if ((query.kind && !query.kind->empty() && (*row)["document_kind"] != *query.kind) ||
            (!query.scope.empty() && (*row)["scope"] != query.scope) ||
            (!query.task_id.empty() && !(*row)["task_id"].is_null() &&
             (*row)["task_id"] != query.task_id))
            wire_json::put(&metadata, "lookup_status", "not_in_scope");
        else {
            wire_json::put(&metadata, "lookup_status", "found");
            hits.push_back(*transfer::move(row));
        }
    } else {
        auto current =
            one(data, "SELECT successors_json FROM memory_revisions WHERE document_id=?1", ref);
        auto links =
            current && current->is_null()
                ? one(catalog,
                      "SELECT successors_json FROM archive_records WHERE document_id=?1 AND json_extract(document_json,'$.document_id')=?1",
                      ref)
                : transfer::move(current);
        if (!links)
            return {};
        if (links->is_null())
            wire_json::put(&metadata, "lookup_status", "not_found");
        else {
            if (!links->is_array())
                return {};
            for (auto item = (*links).cbegin(); item != (*links).cend(); ++item)
                if (!item->is_string())
                    return {};
            wire_json::put(&metadata, "lookup_status", links->empty() ? "retired" : "superseded");
            wire_json::put(&metadata, "successors", *transfer::move(links));
        }
    }
    if (ir::validate_wire_json(&hits) || ir::validate_wire_json(&metadata))
        return {};
    return recall::FacetReply{
        true, transfer::move(query).provider, hits.dump(), metadata.dump(), {}};
}
}
