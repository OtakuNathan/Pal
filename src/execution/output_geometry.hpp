#pragma once
#include "pal_native/tool_effect.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>
#include <string_view>

namespace pal::native_v1::execution {
inline constexpr std::size_t default_inline_chars = 5000;
inline constexpr std::string_view inline_truncation_marker =
    "\n...[truncated by native execution]...\n";
// Positions are Python/IR Unicode code-point counts, not UTF-8 byte offsets.
// Only geometry crosses Portal; the original text remains with its owner.
using Position = std::uint64_t;
enum class OutputCode { ok = 0, invalid_request, invalid_span };
enum class PreviewKind { full = 1, edges, empty, prefix_or_fact };
struct Segment {
    Position begin, end, display_begin;
};
struct PreviewPlan {
    OutputCode code = OutputCode::ok;
    PreviewKind kind{};
    Position characters = 0;
    std::array<Segment, 2> segments{};
    unsigned count = 0;
};
struct HeadTailFacts {
    Position text, allowance, marker;
};
struct Span {
    Position begin, end, start_line, end_line, visible_begin, visible_end, line_length;
};
struct SpillFacts {
    Position text, limit, preview_cap, hint, marker;
    std::vector<Span> spans;
};
struct SpillPlan {
    PreviewPlan preview;
    OutputCode proof = OutputCode::ok;
    std::vector<Span> spans{};
};

[[nodiscard]] constexpr PreviewPlan head_tail(HeadTailFacts facts) noexcept {
    if (!facts.marker)
        return {OutputCode::invalid_request};
    if (facts.text <= facts.allowance)
        return {OutputCode::ok, PreviewKind::full, facts.text, {{{0, facts.text, 0}, {}}}, 1};
    if (facts.allowance < facts.marker)
        return {OutputCode::ok, PreviewKind::empty};
    auto usable = facts.allowance - facts.marker;
    auto head = usable / 2 + usable % 2, tail = usable / 2;
    return {OutputCode::ok,
            PreviewKind::edges,
            facts.allowance,
            {{{0, head, 0}, {facts.text - tail, facts.text, head + facts.marker}}},
            2};
}
[[nodiscard]] constexpr PreviewPlan spill_layout(SpillFacts const* facts) noexcept {
    if (!facts->marker || !facts->limit || facts->text <= facts->limit)
        return {OutputCode::invalid_request};
    // The existing minimum envelope reserves four characters outside hint
    // and body. Saturating subtraction preserves tiny budgets without wrap.
    auto remaining = facts->hint < facts->limit ? facts->limit - facts->hint : 0;
    auto allowance = std::min(facts->preview_cap, remaining > 4 ? remaining - 4 : 0);
    if (allowance < facts->marker)
        return {OutputCode::ok, PreviewKind::prefix_or_fact, allowance};
    return head_tail({facts->text, allowance, facts->marker});
}
[[nodiscard]] constexpr bool valid_span(Span const s, Position text) noexcept {
    return s.begin <= s.end && s.end <= text && s.start_line > 0 && s.start_line <= s.end_line &&
           s.visible_begin <= s.visible_end && s.visible_end <= s.line_length &&
           s.end - s.begin == s.visible_end - s.visible_begin;
}
[[nodiscard]] inline SpillPlan spill(SpillFacts const facts) {
    SpillPlan result{spill_layout(&facts)};
    if (result.preview.code != OutputCode::ok || result.preview.count == 0)
        return result;
    // Validate the complete proof before emitting even one projected span.
    // Invalid evidence cannot be converted into widened edit authority.
    for (auto span = facts.spans.cbegin(); span != facts.spans.cend(); ++span)
        if (!valid_span(*span, facts.text)) {
            result.proof = OutputCode::invalid_span;
            return result;
        }
    for (unsigned i = 0; i < result.preview.count; ++i) {
        auto segment = result.preview.segments[i];
        for (auto span = facts.spans.cbegin(); span != facts.spans.cend(); ++span) {
            auto begin = std::max(span->begin, segment.begin),
                 end = std::min(span->end, segment.end);
            if (end <= begin)
                continue;
            // The above invariant and internally constructed segments bound every
            // addition by an existing source/preview/line end, including u64 max.
            result.spans.push_back({segment.display_begin + (begin - segment.begin),
                                    segment.display_begin + (end - segment.begin), span->start_line,
                                    span->end_line, span->visible_begin + (begin - span->begin),
                                    span->visible_begin + (end - span->begin), span->line_length});
        }
    }
    return result;
}

enum class PresentationKind { complete = 1, rejected, failed };
enum class MetadataField : unsigned {
    failure_core = 1,
    effect = 2,
    operation_result = 4,
    effect_receipt = 8,
    delivery_error = 16,
    recovery = 32,
    affordances = 64
};
struct PresentationFacts {
    PresentationKind kind;
    ir::Effect effect;
    bool report_effect, delivery_error, recovery, affordances, operation_result, effect_receipt;
};
struct MetadataPlan {
    OutputCode code;
    unsigned fields = 0;
};
[[nodiscard]] constexpr MetadataPlan metadata(PresentationFacts const facts) noexcept {
    using ir::Effect;
    if (facts.kind < PresentationKind::complete || facts.kind > PresentationKind::failed ||
        facts.effect < Effect::none || facts.effect > Effect::unknown ||
        (facts.kind != PresentationKind::complete &&
         (facts.report_effect || facts.delivery_error)) ||
        (facts.kind != PresentationKind::failed &&
         (facts.operation_result || facts.effect_receipt)) ||
        (facts.kind == PresentationKind::rejected && facts.effect != Effect::not_started))
        return {OutputCode::invalid_request};
    unsigned fields = 0;
    auto add = [out = &fields](MetadataField field) constexpr {
        *out |= static_cast<unsigned>(field);
    };
    if (facts.kind != PresentationKind::complete) {
        add(MetadataField::failure_core);
        if (facts.operation_result)
            add(MetadataField::operation_result);
        if (facts.effect_receipt)
            add(MetadataField::effect_receipt);
    } else {
        if (facts.report_effect || facts.delivery_error ||
            (facts.effect != Effect::none && facts.effect != Effect::applied) ||
            (facts.recovery && facts.effect == Effect::applied))
            add(MetadataField::effect);
        if (facts.delivery_error)
            add(MetadataField::delivery_error);
    }
    if (facts.recovery)
        add(MetadataField::recovery);
    if (facts.affordances)
        add(MetadataField::affordances);
    return {OutputCode::ok, fields};
}
}
