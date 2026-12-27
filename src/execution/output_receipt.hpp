#pragma once
#include <pal_native/transfer.hpp>

#include "output_geometry.hpp"
#include "snapshot_file_io.hpp"
#include <pal_native/utf8_validate.hpp>
#include <optional>

namespace pal::native_v1::execution {
namespace snapshot_files = snapshots::files;

struct SpillOutcome {
    std::string text;
    std::optional<execution::snapshots::Ref> capture;
};

// Input has already crossed the UTF-8 validation boundary. Count Unicode
// scalars as Python len(str) does. Keep snapshot positions in bytes.
inline std::size_t prefix_bytes(std::string_view text, std::size_t chars) noexcept {
    if (text.size() <= chars)
        return text.size();
    std::size_t pos = 0;
    while (pos < text.size() && chars) {
        pos = utf8::suffix_begin(text, pos + 1);
        --chars;
    }
    return pos;
}

inline std::string clamp_inline_text(std::string text, std::size_t max_chars) {
    if (prefix_bytes(text, max_chars) == text.size())
        return text;
    constexpr auto marker = inline_truncation_marker;
    // Only edge lengths matter. Avoid counting the entire omitted middle.
    auto plan = execution::head_tail({max_chars + 1, max_chars, marker.size()});
    if (plan.code != execution::OutputCode::ok || plan.kind != execution::PreviewKind::edges ||
        plan.count != 2) {
        return text.substr(0, prefix_bytes(text, max_chars));
    }
    std::string out;
    out.reserve(max_chars);
    out.append(text, 0, prefix_bytes(text, plan.segments[0].end));
    out.append(marker);
    auto tail = text.size();
    for (auto n = plan.segments[1].end - plan.segments[1].begin; n && tail; --n)
        tail = utf8::prefix_end(text, tail - 1);
    out.append(text, tail, std::string::npos);
    return out;
}

inline SpillOutcome unavailable(std::string text, std::size_t max_chars, std::string_view reason) {
    auto preview = clamp_inline_text(transfer::move(text), max_chars);
    preview.append("\n[snapshot unavailable: ").append(reason).append("]");
    return {transfer::move(preview), {}};
}
inline SpillOutcome spill_failed(std::string text, std::size_t max_chars,
                                 snapshot_files::Failure error) {
    return unavailable(transfer::move(text), max_chars,
                       "stage=" + std::to_string(static_cast<int>(error.stage)) +
                           " code=" + std::to_string(static_cast<int>(error.code)) +
                           " errno=" + std::to_string(error.system_error) +
                           " cleanup=" + std::to_string(error.cleanup_error));
}
inline SpillOutcome spill_or_clamp(std::string text, std::size_t max_chars,
                                   std::string_view snapshot_root) {
    if (prefix_bytes(text, max_chars) == text.size())
        return {transfer::move(text), {}};
    if (snapshot_root.empty())
        return {max_chars ? clamp_inline_text(transfer::move(text), max_chars)
                          : "[output omitted: budget exhausted]",
                {}};

    auto identity = snapshot_files::fresh_identity();
    if (!identity.failure.ok())
        return unavailable(transfer::move(text), max_chars, "identity generation failed");
    auto id = transfer::move(identity).value;
    using Writer = snapshot_files::OpenWriter;
    auto opened = Writer::open({std::string(snapshot_root), id, {}, "full"});
    if (!opened.failure.ok())
        return spill_failed(transfer::move(text), max_chars, opened.failure);
    auto written = Writer::append(transfer::move(opened).value, text);
    if (!written.failure.ok())
        return spill_failed(transfer::move(text), max_chars, written.failure);
    auto finished = Writer::finish(transfer::move(written).value);
    if (!finished.failure.ok())
        return spill_failed(transfer::move(text), max_chars, finished.failure);

    std::string hint = "\n[spilled snapshot_id=\"" + id +
                       "\" total_bytes=" + std::to_string(text.size()) +
                       "; call read_result_snapshot to inspect]";
    // The read receipt is always visible and consumes none of the preview budget.
    auto preview = clamp_inline_text(transfer::move(text), max_chars);
    preview.append(hint);
    return {transfer::move(preview), transfer::move(finished).value};
}

}
