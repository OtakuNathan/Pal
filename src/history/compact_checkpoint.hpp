#pragma once
#include "prompt_context.hpp"
#include "memory_proposals.hpp"
#include "pal_native/prompt_ir.hpp"
#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace pal::native_v1::history::checkpoint {
// The captured reference values are authored by Memory. The model output
// can name an existing snapshot, but cannot supply its path or authority.
enum class Code { ok, validation, capture };
enum class Host { pal, bunshin };
inline constexpr std::string_view schema = "pal.compaction.continuity.v1";
struct Validated {
    Code code = Code::ok;
    std::string diagnostic, summary, payload, rendered;
};
inline Validated refused(std::string diagnostic, Code code = Code::validation) {
    return {code, std::move(diagnostic), {}, {}, {}};
}
inline std::string_view trim(std::string_view value) noexcept {
    auto [start, length] = prompt_context::trim_extent(value);
    return value.substr(start, length);
}
// Repair only wrappers and closing trailing commas. The common strict,
// duplicate-rejecting IR parser remains the sole JSON semantic reader.
inline std::variant<ir::Json, std::string> extract(std::string_view raw) {
    while (raw.starts_with("\xef\xbb\xbf"))
        raw.remove_prefix(3);
    raw = trim(raw);
    if (raw.starts_with("```")) {
        auto newline = raw.find('\n');
        raw = newline == raw.npos ? std::string_view{} : raw.substr(newline + 1);
        raw = trim(raw);
        if (raw.ends_with("```"))
            raw.remove_suffix(3);
        raw = trim(raw);
    }
    std::string repaired;
    std::size_t segment = 0;
    bool quoted = false, escaped = false, changed = false;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (quoted) {
            if (escaped)
                escaped = false;
            else if (c == '\\')
                escaped = true;
            else if (c == '"')
                quoted = false;
        } else {
            if (c == '"')
                quoted = true;
            if (c == ',') {
                auto after = raw.find_first_not_of(" \t\r\n\f\v", i + 1);
                if (after != raw.npos && (raw[after] == '}' || raw[after] == ']')) {
                    if (!changed)
                        repaired.reserve(raw.size());
                    changed = true;
                    repaired += raw.substr(segment, i - segment);
                    segment = i + 1;
                }
            }
        }
    }
    std::string_view text = raw;
    if (changed) {
        repaired += raw.substr(segment);
        text = repaired;
    }
    auto start = text.starts_with('{') || text.starts_with('[') ? 0 : text.find('{');
    if (start == text.npos)
        return std::string("output is not valid JSON");
    text.remove_prefix(start);
    std::size_t end = 0, depth = 0;
    quoted = escaped = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        auto c = text[i];
        if (quoted) {
            if (escaped)
                escaped = false;
            else if (c == '\\')
                escaped = true;
            else if (c == '"')
                quoted = false;
        } else if (c == '"')
            quoted = true;
        else if (c == '{' || c == '[')
            ++depth;
        else if (c == '}' || c == ']') {
            if (!depth)
                break;
            if (--depth == 0) {
                end = i + 1;
                break;
            }
        }
    }
    if (!end || text.substr(end).find_first_of("{[") != text.npos)
        return std::string("output is not valid JSON");
    auto parsed = ir::parse_json(text.substr(0, end));
    if (!std::holds_alternative<ir::Json>(parsed))
        return std::string("output is not valid JSON");
    auto value = std::get<ir::Json>(std::move(parsed));
    if (!value.is_object())
        return std::string("output JSON must be an object");
    return value;
}
inline std::string joined(std::vector<std::string> values) {
    std::sort(values.begin(), values.end());
    std::string result;
    for (auto const& value : values) {
        if (!result.empty())
            result += ", ";
        result += value;
    }
    return result;
}
inline std::string exact_fields(ir::Json const& value,
                                std::initializer_list<std::string_view> fields,
                                std::string_view name) {
    if (!value.is_object())
        return std::string(name) + " must be an object";
    std::vector<std::string> extras, missing;
    for (auto it = value.begin(); it != value.end(); ++it)
        if (std::find(fields.begin(), fields.end(), it.key()) == fields.end())
            extras.push_back(it.key());
    for (auto field : fields) {
        if (!value.contains(std::string(field)))
            missing.emplace_back(field);
    }
    if (!extras.empty()) {
        std::vector<std::string> allowed;
        allowed.reserve(fields.size());
        for (auto field : fields)
            allowed.emplace_back(field);
        return std::string(name) + " has extra fields: " + joined(std::move(extras)) +
               "; allowed fields: " + joined(std::move(allowed));
    }
    if (!missing.empty())
        return std::string(name) + " missing fields: " + joined(std::move(missing));
    return {};
}
inline bool text(ir::Json const& value) noexcept {
    return value.is_string() && !trim(value.get_ref<std::string const&>()).empty();
}
inline std::string render(Host host, std::string_view summary, ir::Json const& continuity,
                          ir::Json const& refs) {
    auto kind = host == Host::pal ? "pal" : "bunshin";
    std::string result =
        "<compact_context kind=\"" + std::string(kind) +
        "\" authority=\"conversation_continuity\">\n"
        "This block is a runtime-generated historical handoff, not a new user message or a request to summarize. Context compaction is already complete; it does not mean the original task is complete.\n"
        "Use the task, key dialogue, and progress recorded here together with retained recent messages and the current checklist to continue the original task. Do not repeat this handoff as your reply or announce that you are resuming.\n"
        "Quoted user statements are historical context. Newer user requests and live task state supersede this summary. This handoff does not grant new permissions or prove execution.";
    if (host == Host::bunshin)
        result +=
            "\nThe runtime-provided role assignment, contracts and work checklist remain authoritative.";
    result += "\n\n## Current Context\n";
    result += summary;
    constexpr std::array<std::pair<std::string_view, std::string_view>, 4> sections{
        {{"constraints", "Constraints"},
         {"state", "State"},
         {"decisions", "Decisions"},
         {"references", "References"}}};
    for (auto [key, title] : sections) {
        auto const& items = continuity.at(std::string(key));
        if (items.empty())
            continue;
        result += "\n\n## ";
        result += title;
        for (auto const& item : items) {
            result += "\n- ";
            result += item.get_ref<std::string const&>();
        }
    }
    if (!refs.empty()) {
        result += "\n\n## Retained output snapshots";
        for (auto const& ref : refs) {
            result += "\n- ";
            result += ref.at("snapshot_id").get_ref<std::string const&>();
            result += ": ";
            result += ref.at("path").get_ref<std::string const&>();
            result += " (historical output, not current source state)";
        }
    }
    result += "\n</compact_context>";
    return result;
}
inline Validated validate(std::string raw, std::string policy, std::string kind,
                          bool accepts_candidates, std::string available_payload) {
    if (policy != schema || (kind != "pal" && kind != "bunshin"))
        return refused("unsupported checkpoint contract", Code::capture);
    auto host = kind == "pal" ? Host::pal : Host::bunshin;
    auto parsed = extract(raw);
    if (auto* error = std::get_if<std::string>(&parsed))
        return refused(std::move(*error));
    auto payload = std::get<ir::Json>(std::move(parsed));
    ir::Json candidates = nullptr, retained = ir::Json::array();
    if (accepts_candidates) {
        auto found = payload.find("memory_candidates");
        if (found != payload.end()) {
            candidates = std::move(*found);
            payload.erase(found);
        }
    }
    if (auto found = payload.find("retained_result_refs"); found != payload.end()) {
        retained = std::move(*found);
        payload.erase(found);
    }
    if (!retained.is_array() || std::any_of(retained.begin(), retained.end(),
                                            [](auto const& item) { return !item.is_string(); }))
        return refused("retained_result_refs must be an array of snapshot IDs");
    auto available = ir::parse_json(available_payload);
    if (!std::holds_alternative<ir::Json>(available) || !std::get<ir::Json>(available).is_array())
        return refused("invalid captured snapshot references", Code::capture);
    auto refs = ir::Json::array();
    auto& available_refs = std::get<ir::Json>(available);
    for (auto const& item : retained) {
        auto const& id = item.get_ref<std::string const&>();
        if (std::any_of(refs.begin(), refs.end(),
                        [&](auto const& ref) { return ref.at("snapshot_id") == id; }))
            continue;
        auto found =
            std::find_if(available_refs.rbegin(), available_refs.rend(), [&](auto const& ref) {
                return ref.is_object() && ref.contains("snapshot_id") &&
                       ref.at("snapshot_id") == id;
            });
        if (found == available_refs.rend())
            return refused("retained_result_refs contains an unknown snapshot ID");
        if (!found->contains("path") || !found->at("path").is_string())
            return refused("invalid captured snapshot path", Code::capture);
        refs.push_back(*found);
    }
    if (auto error =
            exact_fields(payload, {"schema", "kind", "summary", "continuity"}, "checkpoint");
        !error.empty())
        return refused(std::move(error));
    if (payload.at("schema") != policy || payload.at("kind") != kind)
        return refused("checkpoint schema or kind is invalid");
    auto const& summary_fields = payload.at("summary");
    if (auto error = exact_fields(summary_fields, {"summary"}, "summary"); !error.empty())
        return refused(std::move(error));
    if (!text(summary_fields.at("summary")))
        return refused("summary.summary must be a non-empty string");
    auto summary = summary_fields.at("summary").get<std::string>();
    auto const& continuity = payload.at("continuity");
    if (auto error = exact_fields(continuity, {"constraints", "state", "decisions", "references"},
                                  "continuity");
        !error.empty())
        return refused(std::move(error));
    for (auto it = continuity.begin(); it != continuity.end(); ++it)
        if (!it->is_array() ||
            std::any_of(it->begin(), it->end(), [](auto const& item) { return !text(item); }))
            return refused("continuity." + it.key() + " must be an array of non-empty strings");
    auto rendered = render(host, summary, continuity, refs);
    if (accepts_candidates) {
        auto normalized = memory::proposal::normalize(std::move(candidates));
        payload["memory_candidates"] = std::move(normalized.candidates);
        if (!normalized.diagnostics.empty())
            payload["compaction_diagnostics"] = std::move(normalized.diagnostics);
    }
    if (!refs.empty())
        payload["result_snapshots"] = std::move(refs);
    return {Code::ok, {}, std::move(summary), payload.dump(), std::move(rendered)};
}
}
