#pragma once
#include "../include/pal_native/transfer.hpp"
#include "sqlite_offline.hpp"
#include "sqlite_revision.hpp"

namespace pal::native_v1::memory::offline {
// This entry point writes only reserved, unpublished candidates. A dry run
// uses its own reserved copy and follows the same transaction path.
inline MergeReceipt merge(Selection input, std::vector<ReviewedMerge> rows,
                          ArchiveTokenizer tokenize) noexcept {
    std::vector<std::string> created;
    std::set<std::string> used;
    if (rows.empty() ||
        !workspace(
            input, true,
            [rows = &rows, created = &created, used = &used, tokenize = &tokenize,
             input = &input](sqlite3* data, sqlite3* catalog) {
                auto profile = documents::one(
                    data, "SELECT profile_json FROM memory_embedding_space WHERE singleton=?1",
                    "1");
                if (!profile || !profile->is_object())
                    return false;
                auto* p = &*profile;
                for (auto key : {"provider_id", "model_name", "text_processing_version",
                                 "configuration_fingerprint"})
                    if (!(*p)[key].is_string())
                        return false;
                vectors::Identity identity{(*p)["provider_id"].get<std::string>(),
                                           (*p)["model_name"].get<std::string>(),
                                           {},
                                           (*p)["text_processing_version"].get<std::string>(),
                                           (*p)["configuration_fingerprint"].get<std::string>()};
                if ((*p)["model_revision"].is_string())
                    identity.revision.emplace((*p)["model_revision"].get<std::string>());
                else if (!(*p)["model_revision"].is_null())
                    return false;
                for (auto row = rows->begin(); row != rows->end(); ++row) {
                    auto dto = changes::request(Json::parse(row->request, nullptr, false), false);
                    if (!dto || row->sources.size() < 2 || !(*dto)["payload"].is_object())
                        return false;
                    auto* refs = &(*dto)["payload"]["source_refs"];
                    if (!refs->is_array() || refs->size() != row->sources.size())
                        return false;
                    std::vector<Json> originals;
                    uint64_t latest = 0;
                    for (auto [ref, revision] : row->sources) {
                        if (!used->insert(ref).second || (*refs)[originals.size()] != ref ||
                            !revision || revision >= uint64_t(INT64_MAX))
                            return false;
                        auto deleted = documents::one(
                            catalog, "SELECT 'true' FROM deleted_memories WHERE document_id=?1",
                            ref);
                        auto source = documents::document(data, ref, input->generation);
                        if (!deleted || !deleted->is_null() || !source || !source->is_object())
                            return false;
                        auto* doc = &*source;
                        if ((*doc)["content_revision"] != revision ||
                            (*doc)["document_kind"] != (*dto)["kind"] ||
                            (*doc)["scope"] != (*dto)["scope"] ||
                            (*doc)["task_id"] != (*dto)["task_id"])
                            return false;
                        auto* payloads = &(*dto)["payload"]["source_payloads"];
                        if (!payloads->is_object() || !payloads->contains(ref) ||
                            nlohmann::json((*payloads)[ref]) != nlohmann::json((*doc)["payload"]))
                            return false;
                        if (!(*doc)["canonical_key"].is_null() && (*doc)["canonical_key"] != "" &&
                            (*doc)["canonical_key"] != (*dto)["canonical_key"])
                            return false;
                        latest = std::max(latest, revision);
                        originals.push_back(*transfer::move(doc));
                    }
                    if (row->revision != latest + 1)
                        return false;
                    auto successor = changes::insert(data, *transfer::move(dto), row->revision,
                                                     &identity, *tokenize);
                    if (!successor)
                        return false;
                    for (size_t i = 0; i < originals.size(); ++i)
                        if (!changes::retire(data, row->sources[i].first,
                                             std::exchange(originals[i], {}), *successor,
                                             "dreaming_duplicate_merge"))
                            return false;
                    created->push_back(*transfer::move(successor));
                }
                return true;
            }))
        return {};
    return created;
}
}
