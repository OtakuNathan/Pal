#pragma once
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
}
