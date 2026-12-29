#pragma once
#include "../include/pal_native/transfer.hpp"
#include "epoch.hpp"
#include "../history/frozen_compact_input.hpp"
#include "../model/replay_guard.hpp"

namespace pal::native_v1::prompt {
// Ordinary settled projection excludes raw summary messages. Supply the
// exact closed continuity seal; the selected model history places it.
[[nodiscard]] inline history::TableSeedProjection project_continuity(history::TurnTable* table) {
    return table->project_summary_seed([](auto const* message) {
        return history::compact_continuity(message, model::replay::window_schema);
    });
}
// Common detached text-only history view for human advice and one-shot
// side questions. Neither view publishes an anchor or consumes active R.
struct ClosedContinuity {
    ir::BatchSeries series;
    ir::MessageBatch seed;
    bool handoff = false, incompatible = false;
};
using ClosedContinuityResult = std::variant<ClosedContinuity, history::TableOutcome, EpochFailure>;
[[nodiscard]] inline ClosedContinuityResult
project_closed_continuity(history::TurnTable* table, history::CutAuthority const* cut,
                          history::TurnTable::ClosedContinuityView view) {
    using View = history::TurnTable::ClosedContinuityView;
    auto selected = view == View::idle_control ? table->idle_model_projection()
                                               : table->borrow_closed_model_projection();
    if (!selected.outcome)
        return selected.outcome;
    auto observed = cut->read();
    if (observed.status != history::Status::ok || !observed.stamp)
        return EpochFailure{EpochCode::cut,
                            {},
                            observed.status == history::Status::ok ? history::Status::invalid
                                                                   : observed.status};
    if (observed.stamp->whole > std::numeric_limits<std::size_t>::max() ||
        observed.stamp->intra > std::numeric_limits<std::size_t>::max())
        return history::TableOutcome{history::TableCode::invalid,
                                     "closed continuity cut outside native range"};
    auto result = table->closed_continuity_projection(
        selected.selection,
        {static_cast<std::size_t>(observed.stamp->whole),
         static_cast<std::size_t>(observed.stamp->intra)},
        view, [](auto const* seed) {
            return history::compact_continuity(seed, model::replay::window_schema);
        });
    if (!result.outcome)
        return result.outcome;
    bool handoff = selected.handoff || result.handoff,
         incompatible = selected.incompatible || result.unbound_opaque;
    if (result.seed) {
        auto* seed = &*result.seed;
        if (!seed->wire.messages || !seed->raw)
            return history::TableOutcome{history::TableCode::schema,
                                         "invalid closed continuity seal"};
        handoff |= seed->wire.facts.native_window;
        incompatible |= seed->wire.facts.unbound_reasoning;
    }
    if (result.adjustment) {
        if (result.seed || !result.adjustment->series)
            return history::TableOutcome{history::TableCode::schema,
                                         "invalid closed continuity adjustment"};
    }
    return ClosedContinuity{result.adjustment ? std::exchange(result.adjustment->series, {})
                                              : transfer::move(selected).series,
                            result.seed ? std::exchange(result.seed->wire.messages, {})
                                        : ir::MessageBatch{},
                            handoff, incompatible};
}

}
