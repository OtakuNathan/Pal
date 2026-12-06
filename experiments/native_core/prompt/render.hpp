#pragma once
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
inline RenderGroups group_blocks(RenderBlocks blocks) {
    RenderGroups result;
    result.values.reserve(blocks.values.size());
    for (auto& block : blocks.values) {
        auto body = std::move(block.body);
        if (defaults(block.id))
            body = "<pal_defaults key=\"" + block.id + "\">\n" + body + "\n</pal_defaults>";
        if (result.values.empty() || result.values.back().tag != block.tag)
            result.values.push_back({std::move(block.tag), std::move(body)});
        else {
            result.values.back().body += "\n\n";
            result.values.back().body += body;
        }
    }
    return result;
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
        auto const& group = groups.values[i];
        if (!valid_tag(group.tag))
            return {RenderCode::invalid_tag, i, {}};
        if (i)
            result.text += "\n\n";
        if (group.body.empty())
            continue;
        result.text += '<';
        result.text += group.tag;
        result.text += ">\n";
        result.text += group.body;
        result.text += "\n</";
        result.text += group.tag;
        result.text += '>';
    }
    return result;
}
}
