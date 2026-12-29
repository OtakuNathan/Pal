#pragma once
#include "pal_native/prompt_ir.hpp"
#include "pal_native/utf8_whitespace.hpp"
#include "table_outcome.hpp"

namespace pal::native_v1::history {
// Native text spelling shared by the frozen model projection and the
// exact-record display receipt. No retained borrow or rendering authority
// escapes the native semantic record.
inline std::string summary_rendered_text(ir::Message const* seed) {
    std::string text;
    for (auto part = seed->parts.begin(); part != seed->parts.end(); ++part) {
        if (auto* p = std::get_if<ir::Text>(&*part))
            text += p->text;
        else if (auto* r = std::get_if<ir::ToolResult>(&*part))
            text += r->content;
    }
    auto [start, size] = utf8::trim_extent(text);
    text.erase(start + size);
    text.erase(0, start);
    return text;
}
inline std::string continuity_reference_text(std::string rendered) {
    if (!rendered.starts_with("<conversation_summary") && !rendered.starts_with("<compact_context"))
        rendered.assign("<conversation_summary>\n" + rendered + "\n</conversation_summary>");
    rendered += "\n\n";
    return rendered;
}
struct SummaryPresentation {
    TableOutcome outcome;
    std::string source_id{}, rendered{}, standalone{}, metadata{}, anchor{}, replay{};
};
// Sealed record only. The legacy display payload and any replay carrier are
// detached values, not authority to alter the history or selected model.
inline SummaryPresentation summary_presentation(ir::Message const* seed,
                                                ir::Json const* turn_metadata) {
    SummaryPresentation result{{}, seed->message_id};
    auto metadata =
        ir::MessageView(lease::access::make_ro(std::as_const(*seed))).legacy_owner_fields();
    // The existing record-to-Python converter separates assistant diagnostics
    // from message.metadata. The public summary view has the same boundary.
    if (seed->role == ir::Role::assistant)
        metadata.erase("provider_response_metadata");
    result.metadata.assign(metadata.dump());
    if (seed->replay) {
        auto const* replay = &*seed->replay;
        result.replay.assign(
            ir::Json{{"wire_shape", replay->shape.value},
                     {"endpoint_id", replay->endpoint_id},
                     {"model_id", replay->model_id},
                     {"payload", replay->payload},
                     {"source_payload",
                      replay->source_payload ? *replay->source_payload : ir::Json(nullptr)}}
                .dump());
    }
    if (seed->replay && seed->replay->payload.contains("_pal_compaction")) {
        result.anchor.assign("null");
    } else {
        result.rendered.assign(summary_rendered_text(seed));
        result.standalone.assign(continuity_reference_text(result.rendered));
        auto anchor = turn_metadata->find("continuity_anchor");
        result.anchor.assign(anchor == turn_metadata->end() ? "null" : anchor->dump());
    }
    return result;
}
}
