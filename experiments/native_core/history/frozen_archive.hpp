#pragma once
#include "turn_table.hpp"

namespace pal::native_v1::history {
inline TableRead read_frozen_archive(FrozenSpanPin pin) {
  if(!pin.value) return {{TableCode::invalid, "compact archive source missing"}, {}};
  ArchiveProjection projection;
  for(auto const& turn : pin.value->turns) {
    if(!turn.header) return {{TableCode::invalid, "compact archive source header unavailable"}, {}};
    auto outcome = project_archive_turn(projection, turn.turn_id, turn.header->metadata, turn.messages);
    if(!outcome) return {outcome, {}};
  }
  auto finalized = projection.finalize();
  if(!finalized) return {finalized, {}};
  return {{}, projection.rows.dump()};
}
}
