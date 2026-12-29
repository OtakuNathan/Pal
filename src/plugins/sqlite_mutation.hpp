#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "sqlite_revision.hpp"
namespace pal::native_v1::memory::changes {
inline Reply result(std::string status, std::string ref, Json meta, Json hit) noexcept {
    return {Evidence::returned,  "sqlite_vec_l3", transfer::move(status),
            transfer::move(ref), hit.dump(),      meta.dump()};
}
inline Reply result(std::string status, std::string ref) noexcept {
    return result(transfer::move(status), transfer::move(ref), Json::object(), Json::object());
}

inline Reply result(std::string status, std::string ref, Json meta) noexcept {
    return result(transfer::move(status), transfer::move(ref), transfer::move(meta),
                  Json::object());
}

inline std::optional<Reply> success(sqlite3* data, std::string generation, std::string ref,
                                    Json meta) noexcept {
    auto hit = documents::document(data, ref, generation);
    if (!hit)
        return {};
    if (hit->is_null()) {
        if (!meta.contains("replayed"))
            return {};
        wire_json::replace(&*hit, Json::object());
    }
    return result("ok", transfer::move(ref), transfer::move(meta), *transfer::move(hit));
}
inline std::optional<Reply> remember(sqlite3* data, std::string generation,
                                     vectors::Identity const* id, Json dto,
                                     Tokenizer tokenizer) noexcept {
    auto kind = dto["kind"].get<std::string>();
    if ((kind != "fact" && kind != "case") || (dto["scope"] != "system" && dto["scope"] != "task"))
        return result("invalid", {}, Json::object(), Json::object());
    if ((dto["scope"] == "task") != (!dto["task_id"].is_null() && dto["task_id"] != ""))
        return result("invalid", {}, {{"reason", "task scope requires task_id"}});
    auto fingerprint = digest(canonical(dto));
    if (!fingerprint)
        return {};
    auto* payload = &dto["payload"];
    auto primary = payload->find("event_id");
    auto event = primary == payload->end() || primary->is_null() || *primary == ""
                     ? payload->find("source_event_id")
                     : primary;
    bool exact = kind == "fact" || (event != payload->end() && event->is_string() &&
                                    !text::strip(event->get<std::string>()).empty());
    auto sql =
        "SELECT json_quote('" + kind + ":'||" + kind + "_id) FROM memory_" + kind +
        "s WHERE lifecycle='active' AND scope=json_extract(?1,'$.scope') AND task_id IS json_extract(?1,'$.task_id') AND ";
    if (exact) {
        auto found = one(
            data,
            (sql + "dedupe_fingerprint=json_extract(?1,'$.dedupe_fingerprint') LIMIT 1").c_str(),
            Json{{"dedupe_fingerprint", *fingerprint},
                 {"scope", dto["scope"]},
                 {"task_id", dto["task_id"]}}
                .dump());
        if (!found)
            return {};
        if (found->is_string())
            return success(data, generation, found->get<std::string>(),
                           {{"index_status", "pending"}, {"deduplicated", true}});
    }
    if (!dto["canonical_key"].is_null() && dto["canonical_key"] != "") {
        auto found =
            one(data, (sql + "canonical_key=json_extract(?1,'$.canonical_key') LIMIT 1").c_str(),
                dto.dump());
        if (!found)
            return {};
        if (found->is_string())
            return result("conflict", found->get<std::string>(),
                          {{"reason", "canonical identity exists; use explicit update"}});
    }
    auto ref = insert(data, transfer::move(dto), 1, id, transfer::move(tokenizer));
    if (!ref)
        return {};
    return success(data, generation, *transfer::move(ref), {{"index_status", "pending"}});
}
inline std::optional<Reply> correct(sqlite3* data, sqlite3* catalog, std::string generation,
                                    vectors::Identity const* id, Json patch,
                                    Tokenizer tokenizer) noexcept {
    auto ref = patch["document_id"].get<std::string>();
    auto deleted = one(catalog, "SELECT 'true' FROM deleted_memories WHERE document_id=?1", ref);
    if (!deleted)
        return {};
    auto old = deleted->is_null() ? documents::document(data, ref, generation)
                                  : std::optional<Json>(Json(nullptr));
    if (!old)
        return {};
    if (old->is_null()) {
        auto next =
            one(data, "SELECT successors_json FROM memory_revisions WHERE document_id=?1", ref);
        if (!next || (!next->is_null() && !next->is_array()))
            return {};
        return result(next->is_null() ? "not_found" : "conflict", ref,
                      {{"successors", next->is_null() ? Json::array() : *next}});
    }
    auto base = restore(*old);
    if (!base || !(*old)["content_revision"].is_number_unsigned())
        return {};
    auto updated = *base;
    for (auto [key, value] : patch.items()) {
        if (key == "payload_patch")
            updated["payload"].update(value);
        else if (key != "document_id" && key != "mutation_id" && !value.is_null())
            wire_json::put(&updated, key, std::exchange(value, {}));
    }
    if (nlohmann::json(canonical(*base)) == nlohmann::json(canonical(updated)))
        return success(data, generation, ref, {{"index_status", "pending"}, {"no_changes", true}});
    auto revision = (*old)["content_revision"].get<std::uint64_t>();
    if (revision >= std::numeric_limits<std::int64_t>::max())
        return {};
    auto created =
        insert(data, transfer::move(updated), revision + 1, id, transfer::move(tokenizer));
    if (!created || !retire(data, ref, *transfer::move(old), *created))
        return {};
    return success(data, generation, *transfer::move(created), {{"index_status", "pending"}});
}
inline std::optional<Reply> write(sqlite3* data, sqlite3* catalog, std::string generation,
                                  vectors::Identity const* id, Json dto, Tokenizer tokenizer,
                                  bool update) noexcept {
    std::string key;
    if (dto["mutation_id"].is_string())
        key.assign(dto["mutation_id"].get<std::string>());
    auto fingerprint =
        key.empty() ? std::nullopt
                    : digest({{"operation", update ? "update" : "remember"}, {"request", dto}});
    if (!key.empty()) {
        auto previous = one(
            data,
            "SELECT json_array(request_hash,document_id) FROM memory_mutations WHERE mutation_id=?1",
            key);
        if (!fingerprint || !previous)
            return {};
        if (!previous->is_null()) {
            if (!previous->is_array() || previous->size() != 2 || !(*previous)[1].is_string())
                return {};
            auto ref = (*previous)[1].get<std::string>();
            if ((*previous)[0] != *fingerprint)
                return result("conflict", ref,
                              {{"reason", "mutation_id reused with different arguments"}});
            auto deleted =
                one(catalog, "SELECT 'true' FROM deleted_memories WHERE document_id=?1", ref);
            if (!deleted)
                return {};
            if (!deleted->is_null())
                return result("not_found", ref, {{"replayed", true}, {"forgotten", true}});
            return success(data, generation, ref, {{"replayed", true}});
        }
    }
    auto output =
        update
            ? correct(data, catalog, generation, id, transfer::move(dto), transfer::move(tokenizer))
            : remember(data, generation, id, transfer::move(dto), transfer::move(tokenizer));
    if (output && output->status == "ok" && fingerprint &&
        !execute(
            data,
            "INSERT INTO memory_mutations(mutation_id,request_hash,document_id) VALUES(?1,?2,?3)",
            {key, *fingerprint, output->document}))
        return {};
    return output;
}
}
