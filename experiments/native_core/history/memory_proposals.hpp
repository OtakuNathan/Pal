#pragma once
#include "pal_native/prompt_ir.hpp"
#include "pal_native/text_trim.hpp"
#include <algorithm>
#include <array>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace pal::native_v1::memory::proposal {
using Json = ir::Json;
inline constexpr std::size_t default_limit = 5;
inline constexpr std::array allowed{"kind",        "title",       "summary",      "source_excerpt",
                                    "search_text", "why_durable", "confidence",   "task_id",
                                    "topics",      "star",        "canonical_key"};
inline constexpr std::array star_fields{"situation", "task", "action", "result"};
struct Normalized {
    Json candidates = Json::array();
    std::vector<std::string> diagnostics;
};
using Candidate = std::variant<Json, std::string>;
inline bool allowed_field(std::string_view name) noexcept {
    return std::ranges::any_of(allowed, [&](auto field) { return name == field; });
}
inline bool nonblank(Json const& value) {
    return value.is_string() && !text::strip(value.get<std::string>()).empty();
}
inline bool truthy(Json const& value) {
    if (value.is_null())
        return false;
    if (value.is_boolean())
        return value.get<bool>();
    if (value.is_number())
        return value != 0;
    if (value.is_string())
        return !value.get_ref<std::string const&>().empty();
    return !value.empty();
}
inline Candidate normalize_candidate(Json raw) {
    if (!raw.is_object())
        return std::string("invalid_object");
    Json item = Json::object();
    for (auto it = raw.begin(); it != raw.end(); ++it)
        if (allowed_field(it.key()))
            item[it.key()] = std::move(*it);
    auto kind = item.find("kind");
    if (kind == item.end())
        return std::string("kind:invalid");
    if (kind->is_array())
        return std::string("unhashable type: 'list'");
    if (kind->is_object())
        return std::string("unhashable type: 'dict'");
    if (!kind->is_string())
        return std::string("kind:invalid");
    auto normalized_kind = text::strip(kind->get<std::string>());
    for (auto& ch : normalized_kind)
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch - 'A' + 'a');
    if (normalized_kind != "fact" && normalized_kind != "case")
        return std::string("kind:invalid");
    *kind = normalized_kind;
    auto excerpt = item.find("source_excerpt"), search = item.find("search_text");
    if ((excerpt == item.end() || !truthy(*excerpt)) && search != item.end() &&
        search->is_string()) {
        // Ordered JSON insertion can invalidate iterators. Copy before adding.
        auto value = search->get<std::string>();
        item["source_excerpt"] = std::move(value);
    }
    for (auto key : {"title", "summary", "source_excerpt"}) {
        auto it = item.find(key);
        if (it == item.end() || !nonblank(*it))
            return std::string(key) + ":required_string";
    }
    for (auto key : {"why_durable", "confidence", "task_id", "search_text", "canonical_key"}) {
        auto it = item.find(key);
        if (it == item.end())
            continue;
        if (it->is_null())
            item.erase(it);
        else if (!it->is_string())
            return std::string(key) + ":invalid_string";
    }
    if (auto topics = item.find("topics"); topics != item.end()) {
        if (topics->is_null())
            item.erase(topics);
        else {
            if (topics->is_string()) {
                auto value = topics->get<std::string>();
                *topics = Json::array({std::move(value)});
            }
            if (!topics->is_array() ||
                !std::ranges::all_of(*topics, [](auto const& topic) { return topic.is_string(); }))
                return std::string("topics:invalid_array");
            Json result = Json::array();
            std::set<std::string, std::less<>> seen;
            for (auto const& topic : *topics) {
                auto value = text::strip(topic.template get<std::string>());
                if (!value.empty() && seen.insert(value).second)
                    result.push_back(std::move(value));
            }
            *topics = std::move(result);
        }
    }
    auto star = item.find("star");
    if (normalized_kind == "case") {
        if (star == item.end() || !star->is_object())
            return std::string("star:required_fields");
        Json result = Json::object();
        for (auto key : star_fields) {
            auto field = star->find(key);
            if (field == star->end() || !nonblank(*field))
                return std::string("star:required_fields");
            result[key] = std::move(*field);
        }
        *star = std::move(result);
    } else if (star != item.end()) {
        if (!(star->is_null() || (star->is_object() && star->empty()) || *star == ""))
            return std::string("star:not_allowed_for_fact");
        item.erase(star);
    }
    return item;
}
inline Normalized normalize(Json value, std::optional<std::size_t> limit = default_limit) {
    Normalized result;
    if (value.is_null())
        return result;
    if (!value.is_array()) {
        result.diagnostics.push_back("memory_candidates:invalid_array");
        return result;
    }
    std::size_t index = 0;
    for (auto& raw : value) {
        auto path = "memory_candidates[" + std::to_string(index++) + "]:";
        bool extras = false;
        if (raw.is_object())
            for (auto it = raw.begin(); it != raw.end(); ++it)
                if (!allowed_field(it.key()))
                    extras = true;
        auto item = normalize_candidate(std::move(raw));
        if (auto* failure = std::get_if<std::string>(&item)) {
            result.diagnostics.push_back(path + *failure);
            continue;
        }
        if (extras)
            result.diagnostics.push_back(path + "extra_fields_removed");
        if (limit && result.candidates.size() >= *limit) {
            result.diagnostics.push_back(path + "over_candidate_limit");
            continue;
        }
        result.candidates.push_back(std::get<Json>(std::move(item)));
    }
    return result;
}
enum class Code { ok, malformed, invalid_version };
struct Receipt {
    Code code = Code::ok;
    std::string candidates{}, diagnostics{};
};
inline Receipt normalize_json(std::string raw, bool capped, unsigned limit) {
    auto parsed = ir::parse_json(raw);
    auto* value = std::get_if<Json>(&parsed);
    if (!value)
        return {Code::malformed};
    auto result =
        normalize(std::move(*value), capped ? std::optional<std::size_t>(limit) : std::nullopt);
    return {Code::ok, result.candidates.dump(), Json(std::move(result.diagnostics)).dump()};
}
}
