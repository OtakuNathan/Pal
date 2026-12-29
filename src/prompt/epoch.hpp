#pragma once
#include "surface.hpp"
#include "../history/history_cut.hpp"
#include "../history/turn_table.hpp"

namespace pal::native_v1::prompt {
// The cut owns the epoch and the table owns the preamble; this composition
// adds no second mutable epoch or publication authority.
struct EpochObservation {
    std::uint64_t table{};
    std::string epoch;
    history::TableNumber preamble{};
    [[nodiscard]] bool cold() const noexcept {
        return !preamble.value;
    }
    bool same(EpochObservation const* other) const noexcept {
        return table == other->table && epoch == other->epoch &&
               preamble.value == other->preamble.value;
    }
};
enum class EpochCode { ok, cut, history, stale, layout, author, render, ir };
struct EpochFailure {
    EpochCode code;
    history::TableOutcome history{};
    history::Status cut = history::Status::ok;
    Code layout = Code::ok;
    RenderCode render = RenderCode::ok;
    std::size_t ordinal{};
};
// Author text is already UTF-8/alias-projected by the contribution owner.
// A warm observation does not require fixed system/persona bodies.
// Non-text reference/context payload remains a typed author contribution;
// its native key, role and placement are checked against the layout.
enum class ContributionLifetime { refreshable, fixed_epoch };
struct EpochContribution {
    Fragment fragment;
    FragmentSurfaceFacts facts;
    std::optional<std::string> text;
    std::optional<history::prompt_context::Candidate> context;
    // A fixed authored instruction is published only in a new stable
    // preamble, never as a dynamic source correction in R.
    ContributionLifetime lifetime = ContributionLifetime::refreshable;
};
enum class RuntimePlacement { history, model };
struct EpochInput {
    EpochObservation observed;
    std::string turn, boundary;
    history::TableNumber active;
    std::vector<EpochContribution> contributions;
    RuntimePlacement runtime = RuntimePlacement::history;
    std::optional<history::prompt_context::Checklist> checklist{};
    std::vector<history::TableSelectionPin> settled{};
};
struct EpochPrepared {
    EpochObservation observed;
    std::string turn;
    history::TableNumber active;
    history::TableContextPrepared mutation;
    std::array<std::vector<std::string>, 4> sections;
    std::vector<HistoryStatePlacement> history_states;
    std::string reminder;
};
using EpochRead = std::variant<EpochObservation, EpochFailure>;
using EpochResult = std::variant<EpochPrepared, EpochFailure>;
using FixedEpochResult = std::variant<ir::MessageBatch, EpochFailure>;
// Cold read-only advice and actual prompt preparation share the same
// layout, renderer and stable message construction. No table mutation.
[[nodiscard]] FixedEpochResult prepare_fixed_epoch(std::string epoch,
                                                   std::vector<EpochContribution> contributions);
[[nodiscard]] bool valid_fixed_epoch(ir::MessageBatch const* fixed) noexcept;
using FixedSuccessorResult = std::variant<history::FixedPreambleCommit, EpochFailure>;
[[nodiscard]] FixedSuccessorResult
prepare_fixed_successor(history::OwnerStamp source, std::vector<EpochContribution> contributions);

// The only synchronous local borrows are the two resident-affine owners.
// No reference crosses a suspension. The enclosing publication transaction
// must join the existing result-protection receipt, validate the same
// observation again and publish/abort the actual TurnTable candidate.
[[nodiscard]] EpochRead observe_epoch(history::TurnTable const*, history::CutAuthority const*);
[[nodiscard]] std::optional<EpochFailure> validate_epoch(history::TurnTable const*,
                                                         history::CutAuthority const*,
                                                         EpochObservation, std::string,
                                                         history::TableNumber);
[[nodiscard]] EpochResult prepare_epoch(history::TurnTable*, history::CutAuthority const*,
                                        EpochInput, bool include_refs);
}
