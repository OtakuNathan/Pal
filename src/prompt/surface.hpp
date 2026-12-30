#pragma once
#include "../include/pal_native/transfer.hpp"
#include "layout.hpp"
#include "render.hpp"
#include <array>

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
inline void append_surface(SurfacePlan* result, std::size_t ordinal, Region region,
                           std::string_view id, std::string_view title, std::string_view provider,
                           std::string_view normalized_tag, bool history_state,
                           bool freeze_persona) noexcept {
    switch (region) {
    case Region::system:
        return;
    case Region::developer:
        if (!defaults(id) || (freeze_persona && id == "persona"))
            return;
        break;
    case Region::user:
        if (id == "memory_current_summary" || id.starts_with("l1_recent_context"))
            return;
        break;
    case Region::reminder:
        if (history_state)
            return;
        break;
    default:
        result->code = Code::invalid_manifest;
        result->ordinal = ordinal;
        return;
    }
    auto kind = region == Region::developer ? CandidateKind::instruction
                : region == Region::user    ? CandidateKind::reference
                                            : CandidateKind::runtime;
    std::string_view prefix = kind == CandidateKind::instruction ? "instruction:"
                              : kind == CandidateKind::reference ? "reference:"
                                                                 : "runtime:";
    auto reminder_tag = [](std::string_view name, std::string_view normalized) -> std::string_view {
        if (name == "operating_guidance")
            return "operating_guidance";
        if (name == "memory_guide")
            return "memory_guidance";
        if (name == "skill_guide")
            return "skill_guidance";
        return normalized.empty() ? "runtime_guidance" : normalized;
    };
    auto tag =
        kind == CandidateKind::runtime ? reminder_tag(id, normalized_tag) : std::string_view{};
    std::string key;
    key.reserve(prefix.size() + provider.size() + id.size() + title.size() + 2);
    key += prefix;
    key += provider;
    key += ':';
    key += id;
    key += ':';
    key += title;
    result->entries.push_back({ordinal, kind, transfer::move(key), std::string(tag)});
}
inline SurfacePlan plan_surface(SurfaceManifest manifest) noexcept {
    SurfacePlan result;
    result.entries.reserve(manifest.blocks.size());
    Region previous = Region::system;
    for (std::size_t i = 0; i < manifest.blocks.size(); ++i) {
        auto const* block = &manifest.blocks[i];
        if (block->region < previous || block->region > Region::reminder)
            return {Code::invalid_manifest, i, {}};
        previous = block->region;
        append_surface(&result, i, block->region, block->id, block->title, block->provider,
                       block->normalized_tag, block->history_state, manifest.freeze_persona);
    }
    return result;
}
struct FragmentSurfaceFacts {
    std::string provider, normalized_tag;
    bool authored_id, history_state;
};
struct CompiledSurface;
struct SurfaceCompileInput {
    Manifest layout;
    std::vector<FragmentSurfaceFacts> facts;
    bool freeze_persona;
    CompiledSurface compile(Layout engine) noexcept;
};
struct CompiledSurface {
    Plan layout;
    SurfacePlan surface{};
};
// The layout owns the resolved IDs, titles and order; construct the
// surface from those native values before returning either receipt.
inline CompiledSurface SurfaceCompileInput::compile(Layout engine) noexcept {
    if (layout.fragments.size() != facts.size())
        return {{Code::invalid_manifest, 0, {}}, {}};
    auto plan = engine.compile(std::exchange(layout, {}));
    if (plan.code != Code::ok)
        return {transfer::move(plan), {}};
    SurfacePlan surface;
    surface.entries.reserve(plan.blocks.size());
    for (std::size_t i = 0; i < plan.blocks.size(); ++i) {
        auto const* block = &plan.blocks[i];
        auto const* fact = &facts[block->ordinal];
        auto tag = fact->authored_id ? std::string_view(fact->normalized_tag)
                                     : std::string_view(block->id);
        append_surface(&surface, i, block->region, block->id, block->title, fact->provider, tag,
                       fact->history_state, freeze_persona);
        if (surface.code != Code::ok)
            return {transfer::move(plan), {surface.code, surface.ordinal, {}}};
    }
    return {transfer::move(plan), transfer::move(surface)};
}

inline CompiledSurface compile_surface(Layout const layout, SurfaceCompileInput input) noexcept {
    return input.compile(layout);
}
struct L1SurfaceCompileInput {
    SurfaceCompileInput source;
    std::vector<std::string> bodies; // none on a warm epoch; one value per input on cold
    bool cold;
    bool resident_preamble{};
};
struct HistoryStatePlacement {
    std::size_t ordinal;
    std::string id;
};
struct CompiledL1Surface {
    CompiledSurface base;
    std::array<std::vector<std::string>, 4> sections{};
    std::vector<HistoryStatePlacement> history_states{};
    std::array<RenderGroups, 2> instructions{};
};
// Pure native placement/section ledger. Opaque contributor state stays
// with the plugin ABI; the exact input ordinal joins that payload.
inline CompiledL1Surface compile_l1_surface(Layout const layout,
                                            L1SurfaceCompileInput input) noexcept {
    if ((input.cold && input.bodies.size() != input.source.facts.size()) ||
        (!input.cold && !input.bodies.empty()))
        return {{{Code::invalid_manifest, 0, {}}}};
    auto base = input.source.compile(layout);
    std::array<std::vector<std::string>, 4> sections;
    std::vector<HistoryStatePlacement> history_states;
    if (base.layout.code != Code::ok || base.surface.code != Code::ok)
        return {transfer::move(base)};
    std::array<RenderBlocks, 2> instructions;
    for (auto block = base.layout.blocks.cbegin(); block != base.layout.blocks.cend(); ++block) {
        auto region = static_cast<std::size_t>(block->region) - 1;
        auto const* fact = &input.source.facts[block->ordinal];
        if (block->region == Region::reminder && fact->history_state)
            history_states.push_back({block->ordinal, block->id});
        else
            sections[region].push_back(block->id);
        if (input.cold && region < 2) {
            auto tag = trim_render_text(block->id);
            if (tag.empty())
                tag.assign("system_context");
            instructions[region].values.push_back(
                {block->id, transfer::move(tag), std::exchange(input.bodies[block->ordinal], {})});
        }
    }
    std::array<RenderGroups, 2> groups =
        input.cold
            ? std::array{group_blocks(std::exchange(instructions[0], {}), input.resident_preamble),
                         group_blocks(std::exchange(instructions[1], {}), input.resident_preamble)}
            : std::array<RenderGroups, 2>{};
    return {transfer::move(base), transfer::move(sections), transfer::move(history_states),
            transfer::move(groups)};
}
}
