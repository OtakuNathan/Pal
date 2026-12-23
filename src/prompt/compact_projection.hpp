#pragma once
#include "epoch.hpp"
#include "../history/frozen_compact_input.hpp"
#include "../model/replay_guard.hpp"

namespace pal::native_v1::prompt {
// Detached snapshot of the resident-owned compact source and current
// successor. Capture is read-only, and by itself grants neither a compact
// run nor install/generation authority. Future publication must revalidate
// the cut, its exact frozen span, and the current epoch. The successor
// is only a capture-time observation; R must be recaptured before install.
struct CompactProjection {
    history::OwnerStamp stamp;
    EpochObservation epoch;
    history::FrozenSpanPin source_pin;
    history::FrozenCompactInput source;
    history::CompactSuccessorPin successor;
    std::optional<history::FixedPreambleCommit> next_preamble{};
    std::optional<history::TurnKey> active_tail{};
};
using CompactProjectionResult =
    std::variant<CompactProjection, history::TableOutcome, EpochFailure>;
[[nodiscard]] inline CompactProjectionResult
capture_compact_projection(history::TurnTable const& table, history::CutAuthority const& cut,
                           std::optional<ir::MessageBatch> fixed_handoff = {}, bool handoff = false,
                           std::optional<std::vector<EpochContribution>> next_authors = {},
                           std::optional<history::TurnKey> active_tail = {}, bool hot = false) {
    namespace h = history;
    auto current = cut.read();
    if (current.status != h::Status::ok || !current.stamp)
        return EpochFailure{EpochCode::cut,
                            {},
                            current.status == h::Status::ok ? h::Status::invalid : current.status};
    auto stamp = std::move(*current.stamp);
    // Only the explicit enclosing active-turn owner can supply an exact
    // right token; ordinary idle control keeps the closed-history guard.
    if (hot && (handoff || active_tail))
        return h::TableOutcome{h::TableCode::invalid, "hot compact requires idle resident history"};
    if (handoff && active_tail)
        return h::TableOutcome{h::TableCode::invalid, "handoff requires idle history"};
    auto extent = table.compact_extent(stamp, active_tail);
    if (auto* failure = std::get_if<h::TableOutcome>(&extent))
        return *failure;
    auto observed = observe_epoch(table, cut);
    if (auto* failure = std::get_if<EpochFailure>(&observed))
        return *failure;
    auto epoch = std::get<EpochObservation>(std::move(observed));
    ir::MessageBatch preamble;
    if (epoch.cold()) {
        if (!handoff || !fixed_handoff || !*fixed_handoff)
            return h::TableOutcome{h::TableCode::missing, "compact preamble not committed"};
        preamble = std::move(*fixed_handoff);
        if (!valid_fixed_epoch(preamble))
            return h::TableOutcome{h::TableCode::schema, "invalid handoff fixed instructions"};
    } else {
        if (fixed_handoff)
            return h::TableOutcome{h::TableCode::invalid,
                                   "warm compact cannot replace fixed preamble"};
        auto observed_preamble = table.preamble_batch(epoch.epoch, epoch.preamble);
        if (!observed_preamble.outcome)
            return observed_preamble.outcome;
        preamble = std::move(observed_preamble.messages);
    }
    if (!preamble)
        return h::TableOutcome{h::TableCode::missing, "compact preamble missing"};
    auto captured = table.capture_owned_compact_source(std::get<h::OwnerStamp>(extent));
    if (!captured.outcome)
        return captured.outcome;
    if (captured.summary_only && !handoff)
        return h::TableOutcome{h::TableCode::already_compacted,
                               "left is already the compact summary"};
    auto source =
        h::project_owned_frozen_compact(captured.pin, preamble, true, model::replay::window_schema,
                                        true, table.artifact_projection());
    if (!source.outcome)
        return source.outcome;
    std::optional<h::FixedPreambleCommit> next_preamble;
    if (next_authors) {
        auto prepared = prepare_fixed_successor(stamp, std::move(*next_authors));
        if (auto* failure = std::get_if<EpochFailure>(&prepared))
            return *failure;
        next_preamble.emplace(std::get<h::FixedPreambleCommit>(std::move(prepared)));
    }
    auto successor = h::project_owned_compact_successor(
        table, captured.pin, next_preamble ? next_preamble->messages : std::move(preamble),
        model::replay::window_schema);
    if (!successor.outcome)
        return successor.outcome;
    return CompactProjection{std::move(stamp),         std::move(epoch),
                             std::move(captured.pin),  std::move(source),
                             std::move(successor.pin), std::move(next_preamble),
                             std::move(active_tail)};
}
[[nodiscard]] inline std::optional<history::TableOutcome>
validate_compact_source(history::TurnTable const& table, history::CutAuthority const& cut,
                        CompactProjection const& projection) {
    auto current = cut.read();
    if (current.status != history::Status::ok || !current.stamp ||
        *current.stamp != projection.stamp)
        return history::TableOutcome{history::TableCode::stale, "compact cut changed"};
    auto observed = observe_epoch(table, cut);
    auto* epoch = std::get_if<EpochObservation>(&observed);
    if (!epoch || !epoch->same(projection.epoch))
        return history::TableOutcome{history::TableCode::stale, "compact epoch changed"};
    auto extent = table.compact_extent(projection.stamp, projection.active_tail);
    if (auto* failure = std::get_if<history::TableOutcome>(&extent))
        return *failure;
    auto frozen = table.validate_owned_compact_span(projection.source_pin,
                                                    std::get<history::OwnerStamp>(extent));
    if (!frozen.outcome)
        return frozen.outcome;
    if (!frozen.seen)
        return history::TableOutcome{history::TableCode::stale, "compact frozen source changed"};
    return {};
}
}
