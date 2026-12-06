#pragma once
#include "layout.hpp"
#include "render.hpp"

namespace pal::native_v1::prompt {
// The authors retain body/metadata ownership; the native plan contains only
// exact ordered ordinals, context keys and reminder placement.
enum class CandidateKind { instruction = 1, reference, runtime };
struct SurfaceBlock {
    Region region;
    std::string id, title, provider, normalized_tag;
    bool history_state;
};
struct SurfaceManifest {
    bool freeze_persona;
    std::vector<SurfaceBlock> blocks;
};
struct SurfaceEntry {
    std::size_t ordinal;
    CandidateKind kind;
    std::string key, reminder_tag;
};
struct SurfacePlan {
    Code code = Code::ok;
    std::size_t ordinal = 0;
    std::vector<SurfaceEntry> entries;
};
inline void append_surface(SurfacePlan& result, std::size_t ordinal, Region region,
                           std::string_view id, std::string_view title, std::string_view provider,
                           std::string_view normalized_tag, bool history_state,
                           bool freeze_persona) noexcept {
    CandidateKind kind;
    std::string_view prefix, tag;
    switch (region) {
    case Region::system:
        return;
    case Region::developer:
        if (!defaults(id) || (freeze_persona && id == "persona"))
            return;
        kind = CandidateKind::instruction;
        prefix = "instruction:";
        break;
    case Region::user:
        if (id == "memory_current_summary" || id.starts_with("l1_recent_context"))
            return;
        kind = CandidateKind::reference;
        prefix = "reference:";
        break;
    case Region::reminder:
        if (history_state)
            return;
        kind = CandidateKind::runtime;
        prefix = "runtime:";
        if (id == "operating_guidance")
            tag = "operating_guidance";
        else if (id == "memory_guide")
            tag = "memory_guidance";
        else if (id == "skill_guide")
            tag = "skill_guidance";
        else
            tag = normalized_tag.empty() ? "runtime_guidance" : normalized_tag;
        break;
    default:
        result.code = Code::invalid_manifest;
        result.ordinal = ordinal;
        return;
    }
    std::string key;
    key.reserve(prefix.size() + provider.size() + id.size() + title.size() + 2);
    key += prefix;
    key += provider;
    key += ':';
    key += id;
    key += ':';
    key += title;
    result.entries.push_back({ordinal, kind, std::move(key), std::string(tag)});
}
inline SurfacePlan plan_surface(SurfaceManifest manifest) noexcept {
    SurfacePlan result;
    result.entries.reserve(manifest.blocks.size());
    Region previous = Region::system;
    for (std::size_t i = 0; i < manifest.blocks.size(); ++i) {
        auto const& block = manifest.blocks[i];
        if (block.region < previous || block.region > Region::reminder)
            return {Code::invalid_manifest, i, {}};
        previous = block.region;
        append_surface(result, i, block.region, block.id, block.title, block.provider,
                       block.normalized_tag, block.history_state, manifest.freeze_persona);
    }
    return result;
}
struct FragmentSurfaceFacts {
    std::string provider, normalized_tag;
    bool authored_id, history_state;
};
struct SurfaceCompileInput {
    Manifest layout;
    std::vector<FragmentSurfaceFacts> facts;
    bool freeze_persona;
};
struct CompiledSurface {
    Plan layout;
    SurfacePlan surface;
};
// The layout owns the resolved IDs, titles and order; construct the
// surface from those native values before returning either receipt.
inline CompiledSurface compile_surface(Layout const& layout, SurfaceCompileInput input) noexcept {
    if (input.layout.fragments.size() != input.facts.size())
        return {{Code::invalid_manifest, 0, {}}, {}};
    auto plan = layout.compile(std::move(input.layout));
    if (plan.code != Code::ok)
        return {std::move(plan), {}};
    SurfacePlan surface;
    surface.entries.reserve(plan.blocks.size());
    for (std::size_t i = 0; i < plan.blocks.size(); ++i) {
        auto const& block = plan.blocks[i];
        auto const& facts = input.facts[block.ordinal];
        auto tag =
            facts.authored_id ? std::string_view(facts.normalized_tag) : std::string_view(block.id);
        append_surface(surface, i, block.region, block.id, block.title, facts.provider, tag,
                       facts.history_state, input.freeze_persona);
        if (surface.code != Code::ok)
            return {std::move(plan), {surface.code, surface.ordinal, {}}};
    }
    return {std::move(plan), std::move(surface)};
}

}
