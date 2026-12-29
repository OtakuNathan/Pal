#pragma once
#include "../include/pal_native/transfer.hpp"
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
capture_compact_projection(history::TurnTable const* table, history::CutAuthority const* cut,
                           std::optional<ir::MessageBatch> fixed_handoff, bool handoff,
                           std::optional<std::vector<EpochContribution>> next_authors,
                           std::optional<history::TurnKey> active_tail, bool hot) {
    namespace h = history;
    auto current = cut->read();
    if (current.status != h::Status::ok || !current.stamp)
        return EpochFailure{EpochCode::cut,
                            {},
                            current.status == h::Status::ok ? h::Status::invalid : current.status};
    auto stamp = *transfer::move(current).stamp;
    // Only the explicit enclosing active-turn owner can supply an exact
    // right token; ordinary idle control keeps the closed-history guard.
    if (hot && (handoff || active_tail))
        return h::TableOutcome{h::TableCode::invalid, "hot compact requires idle resident history"};
    if (handoff && active_tail)
        return h::TableOutcome{h::TableCode::invalid, "handoff requires idle history"};
    auto extent = table->compact_extent(stamp, active_tail);
    if (std::holds_alternative<h::TableOutcome>(extent))
        return std::get<h::TableOutcome>(transfer::move(extent));
    auto observed = observe_epoch(table, cut);
    if (std::holds_alternative<EpochFailure>(observed))
        return std::get<EpochFailure>(transfer::move(observed));
    auto epoch = std::get<EpochObservation>(transfer::move(observed));
    std::optional<ir::MessageBatch> selected;
    if (epoch.cold()) {
        if (!handoff || !fixed_handoff || !*fixed_handoff)
            return h::TableOutcome{h::TableCode::missing, "compact preamble not committed"};
        selected.emplace(*transfer::move(fixed_handoff));
        if (!valid_fixed_epoch(&*selected))
            return h::TableOutcome{h::TableCode::schema, "invalid handoff fixed instructions"};
    } else {
        if (fixed_handoff)
            return h::TableOutcome{h::TableCode::invalid,
                                   "warm compact cannot replace fixed preamble"};
        auto observed_preamble = table->preamble_batch(epoch.epoch, epoch.preamble);
        if (!observed_preamble.outcome)
            return observed_preamble.outcome;
        selected.emplace(transfer::move(observed_preamble).messages);
    }
    auto preamble = *transfer::move(selected);
    if (!preamble)
        return h::TableOutcome{h::TableCode::missing, "compact preamble missing"};
    auto captured = table->capture_owned_compact_source(std::get<h::OwnerStamp>(extent));
    if (!captured.outcome)
        return captured.outcome;
    if (captured.summary_only && !handoff)
        return h::TableOutcome{h::TableCode::already_compacted,
                               "left is already the compact summary"};
    auto source =
        h::project_owned_frozen_compact(captured.pin, preamble, true, model::replay::window_schema,
                                        true, table->artifact_projection());
    if (!source.outcome)
        return source.outcome;
    std::optional<h::FixedPreambleCommit> next_preamble;
    if (next_authors) {
        auto prepared = prepare_fixed_successor(stamp, *transfer::move(next_authors));
        if (std::holds_alternative<EpochFailure>(prepared))
            return std::get<EpochFailure>(transfer::move(prepared));
        next_preamble.emplace(std::get<h::FixedPreambleCommit>(transfer::move(prepared)));
    }
    auto successor = h::project_owned_compact_successor(
        table, captured.pin, next_preamble ? next_preamble->messages : transfer::move(preamble),
        model::replay::window_schema);
    if (!successor.outcome)
        return successor.outcome;
    return CompactProjection{transfer::move(stamp),         transfer::move(epoch),
                             transfer::move(captured).pin,  transfer::move(source),
                             transfer::move(successor).pin, transfer::move(next_preamble),
                             transfer::move(active_tail)};
}
[[nodiscard]] inline CompactProjectionResult
capture_compact_projection(history::TurnTable const* table, history::CutAuthority const* cut) {
    return capture_compact_projection(table, cut, {}, false, {}, {}, false);
}

[[nodiscard]] inline CompactProjectionResult
capture_compact_projection(history::TurnTable const* table, history::CutAuthority const* cut,
                           std::optional<ir::MessageBatch> fixed_handoff, bool handoff,
                           std::optional<std::vector<EpochContribution>> next_authors) {
    return capture_compact_projection(table, cut, transfer::move(fixed_handoff), handoff,
                                      transfer::move(next_authors), {}, false);
}

[[nodiscard]] inline CompactProjectionResult
capture_compact_projection(history::TurnTable const* table, history::CutAuthority const* cut,
                           std::optional<ir::MessageBatch> fixed_handoff, bool handoff,
                           std::optional<std::vector<EpochContribution>> next_authors,
                           std::optional<history::TurnKey> active_tail) {
    return capture_compact_projection(table, cut, transfer::move(fixed_handoff), handoff,
                                      transfer::move(next_authors), transfer::move(active_tail),
                                      false);
}

[[nodiscard]] inline std::optional<history::TableOutcome>
validate_compact_source(history::TurnTable const* table, history::CutAuthority const* cut,
                        CompactProjection const* projection) {
    auto current = cut->read();
    if (current.status != history::Status::ok || !current.stamp ||
        *current.stamp != projection->stamp)
        return history::TableOutcome{history::TableCode::stale, "compact cut changed"};
    auto observed = observe_epoch(table, cut);
    auto* epoch = std::get_if<EpochObservation>(&observed);
    if (!epoch || !epoch->same(&projection->epoch))
        return history::TableOutcome{history::TableCode::stale, "compact epoch changed"};
    auto extent = table->compact_extent(projection->stamp, projection->active_tail);
    if (std::holds_alternative<history::TableOutcome>(extent))
        return std::get<history::TableOutcome>(transfer::move(extent));
    auto frozen = table->validate_owned_compact_span(projection->source_pin,
                                                     std::get<history::OwnerStamp>(extent));
    if (!frozen.outcome)
        return frozen.outcome;
    if (!frozen.seen)
        return history::TableOutcome{history::TableCode::stale, "compact frozen source changed"};
    return {};
}
}
