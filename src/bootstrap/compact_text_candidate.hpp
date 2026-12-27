#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "../history/compact_checkpoint.hpp"
#include "compact_proposal_draft.hpp"

namespace pal::native_v1::bootstrap {
// The portable semantic checkpoint schema remains the validation authority.
// This is an ordinary-text candidate only, with neither references nor
// provider/tool authority. The digest binds the validated document to
// the READY run and the subsequent durable archive receipt.
struct CompactTextCandidate {
    std::string identity, rendered;
    ir::TextSummaryRecord summary;
    std::optional<CompactProposalDraft> proposal;
    std::size_t proposal_diagnostics = 0;
};
struct CompactCandidateFailure {
    history::checkpoint::Code code;
    std::string diagnostic;
};
using CompactTextResult = std::variant<CompactTextCandidate, CompactCandidateFailure>;

[[nodiscard]] inline CompactTextResult prepare_compact_text(std::string raw,
                                                            bool accepts_candidates = true) {
    namespace checkpoint = history::checkpoint;
    if (raw.size() > 1024 * 1024)
        return CompactCandidateFailure{checkpoint::Code::validation,
                                       "compact checkpoint exceeds text bound"};
    auto candidate = checkpoint::validate(transfer::move(raw), std::string(checkpoint::schema),
                                          "pal", accepts_candidates, "[]");
    if (candidate.code != checkpoint::Code::ok)
        return CompactCandidateFailure{candidate.code, std::exchange(candidate.diagnostic, {})};
    auto parsed = ir::parse_json(candidate.payload);
    auto* document = std::get_if<ir::Json>(&parsed);
    if (!document || !document->is_object())
        return CompactCandidateFailure{checkpoint::Code::capture,
                                       "invalid validated compact document"};
    std::optional<CompactProposalDraft> proposal;
    auto diagnostics = document->find("compaction_diagnostics");
    std::size_t diagnostic_count = diagnostics == document->end() ? 0 : diagnostics->size();
    auto candidates = document->find("memory_candidates");
    if (candidates != document->end()) {
        if (!candidates->is_array())
            return CompactCandidateFailure{checkpoint::Code::capture,
                                           "invalid validated proposals"};
        if (!candidates->empty())
            proposal.emplace(
                CompactProposalDraft{{},
                                     candidates->dump(),
                                     diagnostics == document->end() ? "[]" : diagnostics->dump()});
        // Preserve the old identity for a proposal-free checkpoint.
        else if (!diagnostic_count)
            document->erase(candidates);
    }
    auto digest = history::prompt_context::digest("pal.native.compact.text.v1:" + document->dump());
    auto* identity = std::get_if<std::string>(&digest);
    if (!identity)
        return CompactCandidateFailure{checkpoint::Code::capture,
                                       "compact candidate digest unavailable"};
    document->erase("schema");
    document->erase("kind");
    document->erase("memory_candidates");
    document->erase("compaction_diagnostics");
    return CompactTextCandidate{
        std::get<std::string>(transfer::move(digest)),
        transfer::move(candidate).rendered,
        {ir::TextSummaryKind::pal, std::get<ir::Json>(transfer::move(parsed))},
        transfer::move(proposal),
        diagnostic_count};
}
}
