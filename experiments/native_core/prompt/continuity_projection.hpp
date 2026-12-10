#pragma once
#include "epoch.hpp"
#include "../history/frozen_compact_input.hpp"
#include "../model/replay_guard.hpp"

namespace pal::native_v1::prompt {
// The ordinary settled projection deliberately excludes summary records.
// The native Prompt owner supplies their single L-owned continuity seal,
// using the same existing projection/cache as the legacy handoff. No
// Python summary context or synthetic right-side user edit is needed.
[[nodiscard]] inline history::TableSeedProjection project_continuity(history::TurnTable& table) {
  auto observed = table.summary_identity();
  if(!observed.outcome) return {{observed.outcome}};
  auto& seed = observed.value;
  if(seed.source_id.empty()) return {};
  if(seed.position != 0) return {{{history::TableCode::schema, "compact continuity is not a standalone seed"}}};
  // The fixed preamble is already separately pinned; continuity goes
  // immediately after it even when the dynamic R starts with developer
  // context. The legacy head guard is satisfied by an empty fixed suffix.
  auto empty = ir::NativeValues::seal_messages({});
  auto* head = std::get_if<ir::MessageBatch>(&empty);
  if(!head) return {{{history::TableCode::schema, "cannot seal continuity boundary"}}};
  return table.project_request_seed(seed.turn_id, {seed.token}, std::move(*head),
                                    [](auto const& message) { return history::compact_continuity(message, model::replay::window_schema); });
}
// Common detached text-only history view for human advice and one-shot
// side questions. Neither view publishes an anchor or consumes active R.
struct ClosedContinuity {
  ir::BatchSeries series;
  ir::MessageBatch seed;
  bool handoff = false, incompatible = false;
};
using ClosedContinuityResult = std::variant<ClosedContinuity, history::TableOutcome, EpochFailure>;
[[nodiscard]] inline ClosedContinuityResult project_closed_continuity(history::TurnTable& table, history::CutAuthority const& cut,
                                                                      history::TurnTable::ClosedContinuityView view) {
  using View = history::TurnTable::ClosedContinuityView;
  auto selected = view == View::idle_control ? table.idle_model_projection() : table.borrow_closed_model_projection();
  if(!selected.outcome) return selected.outcome;
  auto observed = cut.read();
  if(observed.status != history::Status::ok || !observed.stamp)
    return EpochFailure{EpochCode::cut, {}, observed.status == history::Status::ok ? history::Status::invalid : observed.status};
  if(observed.stamp->whole > std::numeric_limits<std::size_t>::max() || observed.stamp->intra > std::numeric_limits<std::size_t>::max())
    return history::TableOutcome{history::TableCode::invalid, "closed continuity cut outside native range"};
  auto result =
      table.closed_continuity_projection(selected.selection, {static_cast<std::size_t>(observed.stamp->whole), static_cast<std::size_t>(observed.stamp->intra)},
                                         view, [](auto const& seed) { return history::compact_continuity(seed, model::replay::window_schema); });
  if(!result.outcome) return result.outcome;
  ClosedContinuity closed{std::move(selected.series), {}, selected.handoff || result.handoff, selected.incompatible || result.unbound_opaque};
  if(result.seed) {
    auto& seed = *result.seed;
    if(!seed.wire.messages || !seed.raw) return history::TableOutcome{history::TableCode::schema, "invalid closed continuity seal"};
    closed.handoff |= seed.wire.facts.native_window;
    closed.incompatible |= seed.wire.facts.unbound_reasoning;
    closed.seed = std::move(seed.wire.messages);
  }
  if(result.adjustment) {
    if(result.seed || !result.adjustment->series) return history::TableOutcome{history::TableCode::schema, "invalid closed continuity adjustment"};
    closed.series = std::move(result.adjustment->series);
  }
  return closed;
}

}
