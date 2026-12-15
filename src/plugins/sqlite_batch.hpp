#pragma once
#include "sqlite_mutation.hpp"
namespace pal::native_v1::memory::changes {
namespace review = review_coordinator;
using Code = review::FacetCode;
using Review = review::FacetReply;
inline Review unavailable(
    std::string diagnostic =
        "Memory review provider outcome unconfirmed; inspect or reopen the batch.") noexcept {
    return {Code::unavailable, {}, {}, {}, {}, std::move(diagnostic)};
}
inline Review receipt(sqlite3* data, std::string batch) noexcept {
    auto record = one(
        data,
        "SELECT json_array(request_hash,results_json) FROM memory_batch_receipts WHERE batch_id=?1",
        batch);
    if (!record)
        return unavailable();
    if (record->is_null())
        return {Code::absent, {}, {}, {}, {}, {}};
    if (!record->is_array() || record->size() != 2 || !(*record)[0].is_string() ||
        !(*record)[1].is_string())
        return unavailable();
    return {Code::ok, (*record)[0].get<std::string>(), (*record)[1].get<std::string>(), {}, {}, {}};
}
inline Review batch_result(std::string status, Json metadata = Json::object(),
                           Json results = Json::array(), Json refs = Json::array()) noexcept {
    std::string diagnostic;
    if (status != "ok") {
        auto reason = metadata.value("reason", std::string{});
        diagnostic = "Batch returned " + status + ". " + (reason.empty() ? "" : reason + "\n") +
                     "Review decisions are saved. Inspect the provider result before retrying.";
    }
    Json payload = {
        {"status", status}, {"results", std::move(results)}, {"metadata", std::move(metadata)}};
    return {Code::ok, {}, refs.dump(), payload.dump(), std::move(status), std::move(diagnostic)};
}
inline bool valid_item(Json const& item) noexcept {
    auto fact = item.at("kind") == "fact";
    if (!fact && item.at("kind") != "case")
        return false;
    if (item.at("scope") != "system" && item.at("scope") != "task")
        return false;
    if ((item.at("scope") == "task") != (!item.at("task_id").is_null() && item.at("task_id") != ""))
        return false;
    for (auto key : {"title", "summary", "search_text"})
        if (text::strip(item.at(key).get<std::string>()).empty())
            return false;
    for (auto key : star)
        if (fact ? item.at(key) != "" : text::strip(item.at(key).get<std::string>()).empty())
            return false;
    return true;
}
inline Review commit_batch(sqlite3* data, sqlite3* catalog, std::string generation,
                           vectors::Identity const& id, review::FacetRequest input,
                           Tokenizer tokenize) noexcept {
    for (auto& ref : input.refs) {
        auto deleted =
            one(catalog, "SELECT 'true' FROM deleted_memories WHERE document_id=?1", ref);
        if (!deleted)
            return unavailable();
        if (!deleted->is_null())
            return {Code::refused,
                    {},
                    {},
                    {},
                    {},
                    "The proposal references forgotten content; review its source again."};
    }
    auto items = Json::parse(input.requests, nullptr, false);
    if (!items.is_array() || items.empty())
        return batch_result("invalid");
    for (auto& raw : items) {
        auto dto = request(std::move(raw), false);
        if (!dto || !valid_item(*dto))
            return batch_result("invalid");
        raw = std::move(*dto);
    }
    auto fingerprint = digest(items);
    if (!fingerprint)
        return unavailable();
    auto prior = receipt(data, input.batch);
    Json results = Json::array(), refs = Json::array();
    if (prior.code == Code::ok) {
        if (prior.digest != *fingerprint)
            return batch_result("conflict", {{"reason", "batch content changed"}});
        refs = Json::parse(prior.refs, nullptr, false);
        if (!refs.is_array() || refs.size() != items.size())
            return unavailable();
        for (auto& ref : refs) {
            if (!ref.is_string() || ref == "")
                return unavailable();
            results.push_back({{"status", "ok"},
                               {"document_id", ref},
                               {"hit", Json::object()},
                               {"projected_entry", nullptr},
                               {"metadata", {{"replayed", true}}}});
        }
        return batch_result("ok", {{"replayed", true}}, std::move(results), std::move(refs));
    }
    if (prior.code != Code::absent || !execute(data, "SAVEPOINT review_items"))
        return unavailable();
    for (auto& dto : items) {
        auto reply = write(data, catalog, generation, id, std::move(dto), tokenize, false);
        if (!reply)
            return unavailable();
        auto meta = Json::parse(reply->metadata, nullptr, false);
        if (!meta.is_object())
            return unavailable();
        if (reply->status != "ok") {
            if (!execute(data, "ROLLBACK TO review_items") ||
                !execute(data, "RELEASE review_items"))
                return unavailable();
            return batch_result(std::move(reply->status), std::move(meta));
        }
        auto hit = Json::parse(reply->hit, nullptr, false);
        if (!hit.is_object())
            return unavailable();
        refs.push_back(reply->document);
        results.push_back({{"status", "ok"},
                           {"document_id", reply->document},
                           {"hit", std::move(hit)},
                           {"projected_entry", nullptr},
                           {"metadata", std::move(meta)}});
    }
    if (!execute(
            data,
            "INSERT INTO memory_batch_receipts(batch_id,request_hash,results_json) VALUES(?1,?2,?3)",
            {input.batch, *fingerprint, refs.dump()}) ||
        !execute(data, "RELEASE review_items"))
        return unavailable();
    return batch_result("ok", {{"projection_failed", false}}, std::move(results), std::move(refs));
}
}
