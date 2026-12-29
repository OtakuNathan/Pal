#pragma once
#include "../include/pal_native/read_range.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "../include/pal_native/utf8_whitespace.hpp"
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace pal::native_v1::prompt {
enum class RenderCode { ok, invalid_tag };
struct RenderBlock {
    std::string id, tag, body;
};
struct RenderBlocks {
    std::vector<RenderBlock> values;
};
struct RenderGroup {
    std::string tag, body;
};
struct RenderGroups {
    std::vector<RenderGroup> values;
};
struct Rendered {
    RenderCode code = RenderCode::ok;
    std::size_t ordinal = 0;
    std::string text;
};
inline bool defaults(std::string_view id) noexcept {
    constexpr std::string_view ids[] = {"persona",      "operating_guidance",        "task_flow",
                                        "tool_routing", "tool_efficiency",           "memory_guide",
                                        "skill_guide",  "knowledge_storage_boundary"};
    for (auto key : ids)
        if (id == key)
            return true;
    return false;
}
// Input bodies/tags are trimmed by the Unicode authoring boundary. Grouping
// and XML construction are pure native value transforms.
inline RenderGroups group_blocks(RenderBlocks blocks, bool resident) {
    RenderGroups result;
    result.values.reserve(blocks.values.size());
    for (auto block = blocks.values.begin(); block != blocks.values.end(); ++block) {
        auto body = std::exchange(block->body, {});
        if (resident && body.empty())
            continue;
        if (!resident && defaults(block->id))
            body.assign("<pal_defaults key=\"" + block->id + "\">\n" + body + "\n</pal_defaults>");
        if (resident) {
            auto existing =
                read_range::first(result.values.begin(), result.values.end(),
                                  [block](auto const* g) { return g->tag == block->tag; });
            if (existing != result.values.end()) {
                existing->body += "\n\n";
                existing->body += body;
                continue;
            }
        }
        if (result.values.empty() || result.values.back().tag != block->tag)
            result.values.push_back({std::exchange(block->tag, {}), transfer::move(body)});
        else {
            result.values.back().body += "\n\n";
            result.values.back().body += body;
        }
    }
    return result;
}
inline RenderGroups group_blocks(RenderBlocks blocks) {
    return group_blocks(transfer::move(blocks), false);
}

inline bool valid_tag(std::string_view tag) noexcept {
    auto alpha = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
    };
    if (tag.empty() || !alpha(tag.front()))
        return false;
    for (char c : tag)
        if (!alpha(c) && !(c >= '0' && c <= '9') && c != '.' && c != '-')
            return false;
    return true;
}
inline Rendered render_groups(RenderGroups groups) {
    Rendered result;
    for (std::size_t i = 0; i < groups.values.size(); ++i) {
        auto const* group = &groups.values[i];
        if (!valid_tag(group->tag))
            return {RenderCode::invalid_tag, i, {}};
        if (i)
            result.text += "\n\n";
        if (group->body.empty())
            continue;
        result.text += '<';
        result.text += group->tag;
        result.text += ">\n";
        result.text += group->body;
        result.text += "\n</";
        result.text += group->tag;
        result.text += '>';
    }
    return result;
}
// All inputs are UTF-8 author values. This stateless renderer owns only
// text placement and markup, never the meaning or source of a contribution.
struct ContextText {
    std::string title, body, update_kind, update_body;
    bool has_body{}, raw{}, has_parts{};
};
struct ContextTextResult {
    std::vector<std::string> parts;
};
inline std::string trim_render_text(std::string value) {
    // The converter admits UTF-8. Inspect only the edge scalars, not every
    // scalar of an already-trimmed long authored body.
    auto begin = utf8::first_nonspace(value);
    auto end = value.size();
    while (end > begin) {
        auto scalar = end - 1;
        while (scalar > begin && (static_cast<unsigned char>(value[scalar]) & 0xc0) == 0x80)
            --scalar;
        auto next = scalar;
        if (!utf8::consume_whitespace(value, &next))
            break;
        end = scalar;
    }
    value.resize(end);
    value.erase(0, begin);
    return value;
}
inline std::string attribute_label(std::string value, std::string fallback) {
    std::string result;
    result.reserve(value.size());
    bool separator = false;
    for (char ch : value) {
        bool allowed = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                       (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '-';
        if (allowed) {
            if (separator)
                result += '_';
            result += ch;
            separator = false;
        } else
            separator = true;
    }
    auto first = result.find_first_not_of('_');
    if (first == result.npos)
        return fallback;
    result.resize(result.find_last_not_of('_') + 1);
    result.erase(0, first);
    return result;
}
inline std::string render_runtime_reminder(std::string body, std::string priority) {
    auto trimmed = trim_render_text(transfer::move(body));
    if (trimmed.empty())
        return {};
    return "<runtime_reminder priority=\"" + attribute_label(transfer::move(priority), "high") +
           "\">\n" + trimmed + "\n</runtime_reminder>";
}
inline ContextTextResult render_context_text(ContextText input) {
    ContextTextResult result;
    auto kind = trim_render_text(std::exchange(input.update_kind, {}));
    if (!kind.empty() && (input.has_body || input.has_parts)) {
        auto update = trim_render_text(std::exchange(input.update_body, {}));
        if (!update.empty())
            result.parts.push_back("<runtime_context_update kind=\"" +
                                   attribute_label(transfer::move(kind), "runtime_context") +
                                   "\">\n" + update + "\n</runtime_context_update>");
    }
    if (input.has_body && input.raw) {
        result.parts.push_back(std::exchange(input.body, {}));
    } else if (input.has_body || input.has_parts) {
        auto content = std::exchange(input.title, {});
        content += input.has_body ? ":\n" : ": attached artifact content is included.";
        if (input.has_body)
            content += input.body;
        auto body = trim_render_text(transfer::move(content));
        if (!body.empty())
            result.parts.push_back("<system-reminder>\n" + body + "\n</system-reminder>");
    }
    return result;
}

}
