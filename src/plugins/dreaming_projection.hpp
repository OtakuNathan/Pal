#pragma once
#include "dreaming_plan.hpp"
#include <algorithm>
#include <array>
#include <set>
namespace pal::native_v1::dreaming::projection {
using Row = nlohmann::ordered_json;
inline Receipt invalid() {
    return {Status::invalid, "invalid Dreaming semantic document"};
}

// Payload values are opaque JSON fragments. Keep their insertion order and
// exact numeric spelling, including identifiers wider than a uint64_t.
inline bool document(Row doc, std::string& out) {
    if (!doc.is_object())
        return false;
    for (auto key : {"document_id", "document_kind", "title", "summary", "search_text", "scope"})
        if (!doc[key].is_string())
            return false;
    if (!doc["content_revision"].is_number_unsigned())
        return false;
    for (auto key : {"task_id", "canonical_key", "created_at", "updated_at"})
        if (!doc[key].is_null() && !doc[key].is_string())
            return false;
    std::set<std::string> topics;
    if (!doc["topics"].is_null()) {
        if (!doc["topics"].is_array())
            return false;
        for (auto const& topic : doc["topics"]) {
            if (!topic.is_string())
                return false;
            topics.emplace(topic.get<std::string>());
        }
    }
    auto text = doc["search_text"];
    if (text == "")
        text = doc["summary"] == "" ? doc["title"] : doc["summary"];
    Row fields = Row::object();
    for (auto key : {"document_id", "content_revision", "created_at", "updated_at"})
        fields[key] = doc[key];
    fields["kind"] = doc["document_kind"];
    fields["title"] = doc["title"];
    fields["summary"] = doc["summary"];
    fields["search_text"] = std::move(text);
    for (auto key : {"scope", "task_id", "canonical_key"})
        fields[key] = doc[key];
    auto& payload = doc["payload"];
    if (!payload.is_object())
        return false;
    constexpr std::array names{"situation_text", "task_text", "action_text", "result_text"};
    out += fields.dump();
    out.pop_back();
    out += ",\"payload\":{";
    bool first = true;
    for (auto it = payload.begin(); it != payload.end(); ++it) {
        if (!it->is_string())
            return false;
        auto const& raw = it->get_ref<std::string const&>();
        if (raw.find('\0') != raw.npos || raw.starts_with("\xEF\xBB\xBF") || !Row::accept(raw))
            return false;
        if (std::find(names.begin(), names.end(), it.key()) != names.end())
            continue;
        if (!first)
            out += ',';
        first = false;
        out += Row(it.key()).dump() + ":" + raw;
    }
    out += "},\"topics\":" + Row(topics).dump();
    for (auto key : names) {
        out += ",\"";
        out += key;
        out += "\":";
        out += payload.contains(key) ? payload[key].get<std::string>() : "\"\"";
    }
    out += '}';
    return true;
}
inline bool documents(Row rows, std::string& out) {
    if (!rows.is_array())
        return false;
    out += '[';
    bool first = true;
    for (auto& doc : rows) {
        if (!first)
            out += ',';
        first = false;
        if (!document(std::move(doc), out))
            return false;
    }
    out += ']';
    return true;
}
inline Receipt project(Action action, std::string wire) {
    if (wire.find('\0') != wire.npos)
        return invalid();
    auto rows = Row::parse(wire, nullptr, false);
    if (!rows.is_array())
        return invalid();
    std::string out;
    if (action == Action::project_documents) {
        if (!documents(std::move(rows), out))
            return invalid();
        return {Status::ok, std::move(out)};
    }
    out += '[';
    for (auto& group : rows) {
        if (!group.is_array() || group.size() != 4 || !group[0].is_string() || group[0] == "" ||
            (group[1] != "fact" && group[1] != "case"))
            return invalid();
        if (out.size() != 1)
            out += ',';
        out +=
            "{\"cluster_id\":" + group[0].dump() + ",\"kind\":" + group[1].dump() + ",\"members\":";
        if (!documents(std::move(group[2]), out))
            return invalid();
        out += ",\"references\":";
        if (!documents(std::move(group[3]), out))
            return invalid();
        out += '}';
    }
    out += ']';
    return {Status::ok, std::move(out)};
}
inline Receipt fingerprints(plan::Json input) {
    if (!plan::id(input["scope"]) || !input["inputs"].is_array())
        return invalid();
    auto prefix = "{\"configuration\":" + input["scope"].dump() + ",\"input\":";
    auto keys = plan::Json::array();
    for (auto const& item : input["inputs"]) {
        if (!item.is_string())
            return invalid();
        auto const& raw = item.get_ref<std::string const&>();
        if (raw.empty() || raw.front() != '{' || raw.find('\0') != raw.npos || !Row::accept(raw))
            return invalid();
        auto key = plan::sha256(prefix + raw + "}");
        if (key.empty())
            return plan::digest_failure();
        keys.push_back(std::move(key));
    }
    return {Status::ok, keys.dump()};
}
}
