#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "dreaming_plan.hpp"

namespace pal::native_v1::dreaming::frontier {
using plan::Json;
using plan::id;
using Keys = std::set<std::string>;
inline Receipt mismatch() {
    return {Status::unavailable, "Dreaming review coverage changed or lost a source or successor"};
}
inline Receipt invalid() {
    return {Status::invalid, "invalid Dreaming review frontier"};
}
inline std::optional<Keys> identities(Json values) {
    Keys result;
    if (!values.is_array())
        return {};
    for (auto value = values.begin(); value != values.end(); ++value)
        if (!id(&*value) || !result.insert(value->get<std::string>()).second)
            return {};
    return result;
}
// Pure reduction over detached document identities. No document body, database
// connection or Python callback survives in the image between model requests.
inline Receipt reduce(Json input) noexcept {
    auto after = identities(std::exchange(input["after"], {}));
    auto frame = std::exchange(input["frame"], {});
    auto* roots = &input["roots"];
    auto* results = &input["results"];
    auto* writes = &input["writes"];
    if (!after || !input["preview"].is_boolean() || !roots->is_array() || !results->is_array() ||
        !writes->is_array())
        return invalid();
    auto buckets = Json::array();
    Json successors = nullptr;
    Keys owned;
    if (frame.is_null()) {
        if (!results->empty() || !writes->empty())
            return invalid();
        for (auto root = (*roots).begin(); root != (*roots).end(); ++root) {
            if (!root->is_array() || root->size() != 2 || !(*root)[1].is_array())
                return invalid();
            auto members = Json::array();
            for (auto ref = (*root)[1].begin(); ref != (*root)[1].end(); ++ref) {
                if (!id(&*ref) || !owned.insert(ref->get<std::string>()).second)
                    return mismatch();
                members.push_back(Json::array({*ref}));
            }
            buckets.push_back(Json::array({buckets.size(), (*root)[0], transfer::move(members)}));
        }
        if (owned != *after)
            return mismatch();
        wire_json::replace(&frame, {{"level", 0u},
                                    {"groups", roots->size()},
                                    {"input_records", owned.size()},
                                    {"notes", Json::array()},
                                    {"replacements", Json::array()}});
    } else {
        if (!frame.is_object())
            return invalid();
        // Completed buckets no longer request model work but their documents
        // must survive every subsequent merge in the private generation.
        auto settled = identities(std::exchange(frame["settled"], {}));
        if (!settled || !frame["nodes"].is_array() || frame["nodes"].empty() ||
            !frame["notes"].is_array() || !frame["replacements"].is_array() ||
            !frame["level"].is_number_unsigned() ||
            frame["level"].get<uint64_t>() == std::numeric_limits<uint64_t>::max() ||
            frame["groups"] != roots->size())
            return invalid();
        owned.merge(*settled);
        Keys created;
        wire_json::replace(&successors, Json::object());
        size_t result_index = 0, write_index = 0;
        for (auto row_it = (frame["nodes"]).begin(); row_it != (frame["nodes"]).end(); ++row_it) {
            auto* row = &*row_it;
            if (!row->is_array() || row->size() != 2 || !(*row)[0].is_number_unsigned() ||
                (*row)[0].get<uint64_t>() >= roots->size() || !(*row)[1].is_array())
                return invalid();
            auto* kind = &(*roots)[(*row)[0].get<size_t>()];
            auto children = Json::array();
            for (auto node = (*row)[1].begin(); node != (*row)[1].end(); ++node) {
                if (!node->is_array() || node->size() != 2 || !id(&(*node)[0]) ||
                    result_index >= results->size())
                    return invalid();
                auto members = identities((*node)[1]);
                if (!members || members->empty())
                    return invalid();
                for (auto ref = (*members).cbegin(); ref != (*members).cend(); ++ref)
                    if (!owned.insert(*ref).second)
                        return mismatch();
                auto* result = &(*results)[result_index++];
                if (!result->is_array() || result->size() != 3 || (*result)[0] != (*node)[0] ||
                    !(*result)[1].is_array() || !(*result)[2].is_array())
                    return invalid();
                for (auto note = (*result)[1].begin(); note != (*result)[1].end(); ++note)
                    if (!note->is_string())
                        return invalid();
                if (!(*result)[1].empty())
                    frame["notes"].push_back({{"cluster_id", (*node)[0]},
                                              {"level", frame["level"]},
                                              {"notes", std::exchange((*result)[1], {})}});
                for (auto sources = (*result)[2].begin(); sources != (*result)[2].end();
                     ++sources) {
                    if (!sources->is_array() || sources->size() < 2 ||
                        write_index >= writes->size())
                        return mismatch();
                    auto* write = &(*writes)[write_index++];
                    if (!write->is_object() || (*write)["source_refs"] != *sources ||
                        !id(&(*write)["new_ref"]))
                        return mismatch();
                    auto next = (*write)["new_ref"].get<std::string>();
                    if (!created.insert(next).second)
                        return mismatch();
                    for (auto source = (*sources).begin(); source != (*sources).end(); ++source) {
                        if (!id(&*source))
                            return invalid();
                        auto key = source->get<std::string>();
                        if (!members->contains(key) || successors.contains(key))
                            return mismatch();
                        wire_json::put(&successors, key, next);
                    }
                    frame["replacements"].push_back(std::exchange(*write, {}));
                }
                children.push_back(std::exchange((*node)[1], {}));
            }
            buckets.push_back(Json::array({(*row)[0], *kind, transfer::move(children)}));
        }
        if (result_index != results->size() || write_index != writes->size())
            return mismatch();
        for (auto key = created.cbegin(); key != created.cend(); ++key)
            if (!owned.insert(*key).second)
                return mismatch();
        for (auto [ref, _] : successors.items())
            owned.erase(ref);
        if (owned != *after)
            return mismatch();
    }
    auto next = plan::tree(
        {{"buckets", transfer::move(buckets)}, {"successors", transfer::move(successors)}});
    if (next.status != Status::ok)
        return next;
    wire_json::put(&frame, "nodes", Json::parse(next.text, nullptr, false));
    if (!frame["nodes"].is_array())
        return invalid();
    for (auto row = frame["nodes"].cbegin(); row != frame["nodes"].cend(); ++row)
        for (auto node = (*row)[1].cbegin(); node != (*row)[1].cend(); ++node)
            for (auto ref = (*node)[1].cbegin(); ref != (*node)[1].cend(); ++ref)
                if (!owned.erase(ref->get<std::string>()))
                    return mismatch();
    wire_json::put(&frame, "settled", transfer::move(owned));
    wire_json::put(&frame, "level", frame["level"].get<uint64_t>() + 1);
    wire_json::put(&frame, "merged_groups", frame["replacements"].size());
    wire_json::put(&frame, "outcome",
                   frame["replacements"].empty()
                       ? "no_changes"
                       : (input["preview"] == true ? "preview" : "merged"));
    return {Status::ok, frame.dump()};
}
// Reconstruct the complete replacement chain at handoff. A settled set
// alone cannot prove that an earlier replacement was not reused or lost.
inline Receipt finish(Json input) noexcept {
    auto* frame = &input["frame"];
    auto* review = &input["review"];
    auto* usage = &input["usage"];
    auto* endpoints = &input["endpoints"];
    if (!frame->is_object() || !(*frame)["nodes"].is_array() || !(*frame)["nodes"].empty() ||
        !(*frame)["groups"].is_number_unsigned() || !(*frame)["notes"].is_array() ||
        !(*frame)["replacements"].is_array() || !usage->is_object() ||
        !(*usage)["cost"].is_number() || !id(&input["config_fingerprint"]) ||
        !endpoints->is_object() || !(*endpoints)["merge"].is_string() ||
        !(*endpoints)["review"].is_string())
        return invalid();
    for (auto key : {"calls", "input_tokens", "output_tokens"})
        if (!(*usage)[key].is_number_unsigned())
            return invalid();
    bool preview = review->is_null();
    if (!preview && (!review->is_object() || !id(&(*review)["generation"]) ||
                     !id(&(*review)["stamp"]) || !(*review)["diagnostics"].is_array()))
        return invalid();
    auto current = identities(std::exchange(input["originals"], {}));
    auto expected = identities(std::exchange(input["documents"], {}));
    auto settled = identities(std::exchange((*frame)["settled"], {}));
    auto* writes = &(*frame)["replacements"];
    if (!current || !expected || !settled || *expected != *settled ||
        (*frame)["input_records"] != current->size() || (*frame)["merged_groups"] != writes->size())
        return mismatch();
    auto outcome = writes->empty() ? "no_changes" : (preview ? "preview" : "merged");
    if ((*frame)["outcome"] != outcome)
        return mismatch();
    Keys issued = *current;
    for (auto write = (*writes).begin(); write != (*writes).end(); ++write) {
        if (!write->is_object() || !id(&(*write)["new_ref"]) ||
            !(*write)["source_refs"].is_array() || (*write)["source_refs"].size() < 2)
            return mismatch();
        auto next = (*write)["new_ref"].get<std::string>();
        if (!issued.insert(next).second)
            return mismatch();
        for (auto source = (*write)["source_refs"].cbegin();
             source != (*write)["source_refs"].cend(); ++source)
            if (!id(&*source) || !current->erase(source->get<std::string>()))
                return mismatch();
        current->insert(transfer::move(next));
    }
    if (*current != *expected)
        return mismatch();
    bool publish = !preview && !writes->empty();
    Json report = {{"outcome", outcome},
                   {"processed_groups", (*frame)["groups"]},
                   {"merged_groups", writes->size()},
                   {"notes", std::exchange((*frame)["notes"], {})},
                   {"usage", std::exchange(*usage, {})},
                   {"endpoints", std::exchange(*endpoints, {})},
                   {"config_fingerprint", std::exchange(input["config_fingerprint"], {})}};
    if (!preview) {
        wire_json::put(&report, "preparation_diagnostics",
                       std::exchange((*review)["diagnostics"], {}));
        wire_json::put(&report, "input_records", (*frame)["input_records"]);
        wire_json::put(&report, "groups", (*frame)["groups"]);
        if (publish) {
            wire_json::put(&report, "replacements", std::exchange(*writes, {}));
            wire_json::put(&report, "generation_id", std::exchange((*review)["generation"], {}));
            wire_json::put(&report, "review_attempt", std::exchange((*review)["stamp"], {}));
        }
    }
    return {Status::ok, Json{{"publish", publish}, {"report", transfer::move(report)}}.dump()};
}
}
