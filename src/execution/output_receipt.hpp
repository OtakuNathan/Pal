#pragma once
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
    static constexpr std::string_view marker = "\n...[truncated by native execution]...\n";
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

inline SpillOutcome spill_or_clamp(std::string text, std::size_t max_chars,
                                   std::string const& snapshot_root) {
    if (prefix_bytes(text, max_chars) == text.size())
        return {std::move(text), {}};
    if (snapshot_root.empty())
        return {max_chars ? clamp_inline_text(std::move(text), max_chars)
                          : "[output omitted: budget exhausted]",
                {}};

    auto unavailable = [&](std::string_view reason) -> SpillOutcome {
        auto preview = clamp_inline_text(std::move(text), max_chars);
        preview.append("\n[snapshot unavailable: ").append(reason).append("]");
        return {std::move(preview), {}};
    };
    auto identity = snapshot_files::fresh_identity();
    if (!identity.failure.ok())
        return unavailable("identity generation failed");
    auto id = std::move(identity.value);
    using Writer = snapshot_files::OpenWriter;
    auto failed = [&](snapshot_files::Failure error) {
        return unavailable("stage=" + std::to_string(static_cast<int>(error.stage)) +
                           " code=" + std::to_string(static_cast<int>(error.code)) +
                           " errno=" + std::to_string(error.system_error) +
                           " cleanup=" + std::to_string(error.cleanup_error));
    };
    auto opened = Writer::open({snapshot_root, id, {}, "full"});
    if (!opened.failure.ok())
        return failed(opened.failure);
    auto written = Writer::append(std::move(opened.value), text);
    if (!written.failure.ok())
        return failed(written.failure);
    auto finished = Writer::finish(std::move(written.value));
    if (!finished.failure.ok())
        return failed(finished.failure);

    std::string hint = "\n[spilled snapshot_id=\"" + id +
                       "\" total_bytes=" + std::to_string(text.size()) +
                       "; call read_result_snapshot to inspect]";
    // The read receipt is always visible and consumes none of the preview budget.
    auto preview = clamp_inline_text(std::move(text), max_chars);
    preview.append(hint);
    return {std::move(preview), std::move(finished.value)};
}

}
