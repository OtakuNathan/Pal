#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/transfer.hpp"
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::history {
// Fixed composition choice for *settled* references when no live Artifact
// owner is available. It never grants a file operation or accepts new input.
enum class HistoricalArtifactProjection { refuse, unavailable };

[[nodiscard]] inline bool has_artifact_refs(ir::Message const* value) noexcept {
    for (auto part = value->parts.begin(); part != value->parts.end(); ++part)
        if (std::holds_alternative<ir::ArtifactRef>(*part))
            return true;
    return false;
}

// A user-side message the tool-context path published: its source is a call of the accepted
// response, and its reference parts are reference material a tool declared, not a person's
// attachment.
[[nodiscard]] inline bool tool_declared_context(ir::Message const* value) noexcept {
    if (value->role != ir::Role::user || !value->message_id.starts_with("tool-context:"))
        return false;
    auto call = value->owner.context.text(ir::ContextField::source_call);
    return call && !call->empty();
}

// The same unavailable-content representation as the legacy model view.
// This is derived solely from the sealed reference descriptors: no path,
// resolver, attachment bytes or actions are accessed. The owning L1 record
// is unchanged. All references are replaced at the first reference position.
[[nodiscard]] inline ir::Message unavailable_artifacts(ir::Message value) {
    std::string text =
        "Attached artifact content is currently unavailable; stable references follow:";
    std::size_t count = 0;
    for (auto part = value.parts.begin(); part != value.parts.end(); ++part) {
        if (auto* ref = std::get_if<ir::ArtifactRef>(&*part)) {
            ++count;
            text += "\n- artifact_id: " + ref->artifact_id +
                    "; file_name: " + (ref->file_name.empty() ? "<unknown>" : ref->file_name) +
                    "; kind: " + (ref->kind.empty() ? "<unknown>" : ref->kind) +
                    "; status: " + (ref->status.empty() ? "unavailable" : ref->status) +
                    "; summary: " + (ref->summary.empty() ? "<none>" : ref->summary);
        }
    }
    if (!count)
        return value;
    auto source = std::exchange(value.parts, {});
    value.parts.reserve(source.size() - count + 1);
    bool inserted = false;
    for (auto part : transfer::Drain{transfer::move(source)}) {
        if (std::holds_alternative<ir::ArtifactRef>(part)) {
            if (!inserted) {
                value.parts.emplace_back(ir::Text{std::exchange(text, {})});
                inserted = true;
            }
        } else
            value.parts.push_back(transfer::move(part));
    }

    return value;
}
}
