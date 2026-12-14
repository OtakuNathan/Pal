#pragma once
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
    for (auto& value : values)
        if (!id(value) || !result.insert(value.get<std::string>()).second)
            return {};
    return result;
}
// Pure reduction over detached document identities. No document body, database
// connection or Python callback survives in the image between model requests.
inline Receipt reduce(Json input) noexcept {
    auto after = identities(std::move(input["after"]));
    auto& frame = input["frame"];
    auto& roots = input["roots"];
    auto& results = input["results"];
    auto& writes = input["writes"];
    if (!after || !input["preview"].is_boolean() || !roots.is_array() || !results.is_array() ||
        !writes.is_array())
        return invalid();
    auto buckets = Json::array();
    Json successors = nullptr;
    Keys owned;
    if (frame.is_null()) {
        if (!results.empty() || !writes.empty())
            return invalid();
        for (auto& root : roots) {
            if (!root.is_array() || root.size() != 2 || !root[1].is_array())
                return invalid();
            auto members = Json::array();
            for (auto& ref : root[1]) {
                if (!id(ref) || !owned.insert(ref.get<std::string>()).second)
                    return mismatch();
                members.push_back(Json::array({ref}));
            }
            buckets.push_back(Json::array({buckets.size(), root[0], std::move(members)}));
        }
        if (owned != *after)
            return mismatch();
        frame = {{"level", 0u},
                 {"groups", roots.size()},
                 {"input_records", owned.size()},
                 {"notes", Json::array()},
                 {"replacements", Json::array()}};
    } else {
        if (!frame.is_object())
            return invalid();
        // Completed buckets no longer request model work but their documents
        // must survive every subsequent merge in the private generation.
        auto settled = identities(std::move(frame["settled"]));
        if (!settled || !frame["nodes"].is_array() || frame["nodes"].empty() ||
            !frame["notes"].is_array() || !frame["replacements"].is_array() ||
            !frame["level"].is_number_unsigned() ||
            frame["level"].get<uint64_t>() == std::numeric_limits<uint64_t>::max() ||
            frame["groups"] != roots.size())
            return invalid();
        owned = std::move(*settled);
        Keys created;
        successors = Json::object();
        size_t result_index = 0, write_index = 0;
        for (auto& row : frame["nodes"]) {
            if (!row.is_array() || row.size() != 2 || !row[0].is_number_unsigned() ||
                row[0].get<uint64_t>() >= roots.size() || !row[1].is_array())
                return invalid();
            auto& kind = roots[row[0].get<size_t>()];
            auto children = Json::array();
            for (auto& node : row[1]) {
                if (!node.is_array() || node.size() != 2 || !id(node[0]) ||
                    result_index >= results.size())
                    return invalid();
                auto members = identities(node[1]);
                if (!members || members->empty())
                    return invalid();
                for (auto const& ref : *members)
                    if (!owned.insert(ref).second)
                        return mismatch();
                auto& result = results[result_index++];
                if (!result.is_array() || result.size() != 3 || result[0] != node[0] ||
                    !result[1].is_array() || !result[2].is_array())
                    return invalid();
                for (auto& note : result[1])
                    if (!note.is_string())
                        return invalid();
                if (!result[1].empty())
                    frame["notes"].push_back({{"cluster_id", node[0]},
                                              {"level", frame["level"]},
                                              {"notes", std::move(result[1])}});
                for (auto& sources : result[2]) {
                    if (!sources.is_array() || sources.size() < 2 || write_index >= writes.size())
                        return mismatch();
                    auto& write = writes[write_index++];
                    if (!write.is_object() || write["source_refs"] != sources ||
                        !id(write["new_ref"]))
                        return mismatch();
                    auto next = write["new_ref"].get<std::string>();
                    if (!created.insert(next).second)
                        return mismatch();
                    for (auto& source : sources) {
                        if (!id(source))
                            return invalid();
                        auto key = source.get<std::string>();
                        if (!members->contains(key) || successors.contains(key))
                            return mismatch();
                        successors[key] = next;
                    }
                    frame["replacements"].push_back(std::move(write));
                }
                children.push_back(std::move(node[1]));
            }
            buckets.push_back(Json::array({row[0], kind, std::move(children)}));
        }
        if (result_index != results.size() || write_index != writes.size())
            return mismatch();
        for (auto const& key : created)
            if (!owned.insert(key).second)
                return mismatch();
        for (auto const& [ref, _] : successors.items())
            owned.erase(ref);
        if (owned != *after)
            return mismatch();
    }
    auto next =
        plan::tree({{"buckets", std::move(buckets)}, {"successors", std::move(successors)}});
    if (next.status != Status::ok)
        return next;
    frame["nodes"] = Json::parse(next.text, nullptr, false);
    if (!frame["nodes"].is_array())
        return invalid();
    for (auto const& row : frame["nodes"])
        for (auto const& node : row[1])
            for (auto const& ref : node[1])
                if (!owned.erase(ref.get<std::string>()))
                    return mismatch();
    frame["settled"] = std::move(owned);
    frame["level"] = frame["level"].get<uint64_t>() + 1;
    frame["merged_groups"] = frame["replacements"].size();
    frame["outcome"] = frame["replacements"].empty()
                           ? "no_changes"
                           : (input["preview"] == true ? "preview" : "merged");
    return {Status::ok, frame.dump()};
}
// Reconstruct the complete replacement chain at handoff. A settled set
// alone cannot prove that an earlier replacement was not reused or lost.
inline Receipt finish(Json input) noexcept {
    auto& frame = input["frame"];
    auto& review = input["review"];
    auto& usage = input["usage"];
    auto& endpoints = input["endpoints"];
    if (!frame.is_object() || !frame["nodes"].is_array() || !frame["nodes"].empty() ||
        !frame["groups"].is_number_unsigned() || !frame["notes"].is_array() ||
        !frame["replacements"].is_array() || !usage.is_object() || !usage["cost"].is_number() ||
        !id(input["config_fingerprint"]) || !endpoints.is_object() ||
        !endpoints["merge"].is_string() || !endpoints["review"].is_string())
        return invalid();
    for (auto key : {"calls", "input_tokens", "output_tokens"})
        if (!usage[key].is_number_unsigned())
            return invalid();
    bool preview = review.is_null();
    if (!preview && (!review.is_object() || !id(review["generation"]) || !id(review["stamp"]) ||
                     !review["diagnostics"].is_array()))
        return invalid();
    auto current = identities(std::move(input["originals"]));
    auto expected = identities(std::move(input["documents"]));
    auto settled = identities(std::move(frame["settled"]));
    auto& writes = frame["replacements"];
    if (!current || !expected || !settled || *expected != *settled ||
        frame["input_records"] != current->size() || frame["merged_groups"] != writes.size())
        return mismatch();
    auto outcome = writes.empty() ? "no_changes" : (preview ? "preview" : "merged");
    if (frame["outcome"] != outcome)
        return mismatch();
    Keys issued = *current;
    for (auto& write : writes) {
        if (!write.is_object() || !id(write["new_ref"]) || !write["source_refs"].is_array() ||
            write["source_refs"].size() < 2)
            return mismatch();
        auto next = write["new_ref"].get<std::string>();
        if (!issued.insert(next).second)
            return mismatch();
        for (auto const& source : write["source_refs"])
            if (!id(source) || !current->erase(source.get<std::string>()))
                return mismatch();
        current->insert(std::move(next));
    }
    if (*current != *expected)
        return mismatch();
    bool publish = !preview && !writes.empty();
    Json report = {{"outcome", outcome},
                   {"processed_groups", frame["groups"]},
                   {"merged_groups", writes.size()},
                   {"notes", std::move(frame["notes"])},
                   {"usage", std::move(usage)},
                   {"endpoints", std::move(endpoints)},
                   {"config_fingerprint", std::move(input["config_fingerprint"])}};
    if (!preview) {
        report["preparation_diagnostics"] = std::move(review["diagnostics"]);
        report["input_records"] = frame["input_records"];
        report["groups"] = frame["groups"];
        if (publish) {
            report["replacements"] = std::move(writes);
            report["generation_id"] = std::move(review["generation"]);
            report["review_attempt"] = std::move(review["stamp"]);
        }
    }
    return {Status::ok, Json{{"publish", publish}, {"report", std::move(report)}}.dump()};
}
}
