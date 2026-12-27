#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "dreaming_image.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <vector>
#include <optional>

namespace pal::native_v1::dreaming::batch {
using Output = nlohmann::json;
using Candidates = std::vector<Output>;
using Prepared = std::variant<Candidates, Receipt>;
Prepared prepare(Output clusters, Output results, Action operation) noexcept;

inline bool string_list(Output const* values) noexcept {
    if (!values->is_array())
        return false;
    for (auto v = values->cbegin(); v != values->cend(); ++v)
        if (!v->is_string())
            return false;
    return true;
}
inline std::optional<bool> approval(Output const* review) noexcept {
    if (!review->is_object() || review->size() != 2 || !review->contains("approved") ||
        !review->at("approved").is_boolean() || !review->contains("issues") ||
        !string_list(&review->at("issues")))
        return {};
    return review->at("approved").get<bool>() && review->at("issues").empty();
}

inline Output keep_result(std::string id, std::vector<std::string> refs, std::string note) {
    return {{"cluster_id", transfer::move(id)},
            {"keep_refs", transfer::move(refs)},
            {"merges", Output::array()},
            {"notes", Output::array({transfer::move(note)})}};
}

// Match the exported strict schema before any enrichment. Insert only
// declared defaults so a missing required field can never be mistaken for
// an optional one. Never echo provider text into a correction instruction.
inline Prepared decode(Output clusters, Output response) noexcept {
    auto bad = [](const char* detail) { return Receipt{Status::invalid, detail}; };
    if (!response.is_object() || response.size() != 1 || !response["clusters"].is_array())
        return bad("expected a JSON object containing only the clusters array");
    auto results = std::exchange(response["clusters"], {});
    if (results.size() != clusters.size())
        return bad("batch must return each supplied cluster exactly once");
    for (auto row_it = (results).begin(); row_it != (results).end(); ++row_it) {
        auto* row = &*row_it;
        if (!row->is_object() || !(*row)["cluster_id"].is_string() ||
            !string_list(&(*row)["keep_refs"]) || !(*row)["merges"].is_array())
            return bad("expected cluster_id, keep_refs and merges for each cluster");
        if (!row->contains("notes"))
            wire_json::put(row, "notes", Output::array());
        if (row->size() != 4 || !string_list(&(*row)["notes"]))
            return bad("invalid cluster fields or notes");
        for (auto merge_it = ((*row)["merges"]).begin(); merge_it != ((*row)["merges"]).end();
             ++merge_it) {
            auto* merge = &*merge_it;
            if (!merge->is_object() || merge->size() != 3 ||
                !string_list(&(*merge)["source_refs"]) || (*merge)["source_refs"].size() < 2 ||
                !(*merge)["reason"].is_string() || (*merge)["reason"] == "" ||
                !(*merge)["entry"].is_object())
                return bad(
                    "each merge requires multiple source_refs, an entry and a nonempty reason");
            auto* entry = &(*merge)["entry"];
            for (auto name : {"title", "summary", "search_text"})
                if (!(*entry)[name].is_string() || (*entry)[name] == "")
                    return bad("expected nonempty title, summary and search_text");
            if (!string_list(&(*entry)["topics"]))
                return bad("topics must be an array of strings");
            for (auto name : {"situation_text", "task_text", "action_text", "result_text"}) {
                if (!entry->contains(name))
                    wire_json::put(entry, name, "");
                if (!(*entry)[name].is_string())
                    return bad("case details must be strings");
            }
            if (entry->size() != 8)
                return bad("unexpected merged memory fields");
        }
    }
    return prepare(transfer::move(clusters), transfer::move(results), Action::enrich);
}
}
