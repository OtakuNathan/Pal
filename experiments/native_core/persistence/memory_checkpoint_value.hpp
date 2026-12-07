#pragma once
#include "pal_native/memory_checkpoint_metadata.hpp"
#include "values.hpp"
#include <algorithm>

namespace pal::native_v1::persistence::memory_metadata {
// Schema writer for detached already-committed metadata. No state or
// publication decisions are made here.
inline Json make_payload(WriteQuery query) {
  std::sort(query.background_ids.begin(), query.background_ids.end());
  Json receipts = Json::object();
  for(auto& row : query.receipts) {
    auto identity = row.op_id;
    receipts[identity] = {{"op_id", std::move(row.op_id)},
                          {"status", std::move(row.status)},
                          {"epoch_before", row.epoch_before},
                          {"epoch_after", row.epoch_after},
                          {"summary_source_id", std::move(row.summary_source_id)},
                          {"source_stamp", std::move(row.source_stamp)},
                          {"successor_turn_id", std::move(row.successor_turn_id)},
                          {"successor_revision", row.successor_revision},
                          {"removed_turn_ids", std::move(row.removed_turn_ids)},
                          {"removed_result_refs", std::move(row.removed_result_refs)},
                          {"cleanup_status", std::move(row.cleanup_status)},
                          {"created_at", std::move(row.created_at)}};
  }
  return {{"context_epoch", query.context_epoch}, {"background_handoff_ids", std::move(query.background_ids)}, {"compaction_receipts", std::move(receipts)}};
}
// The packed shell and typed metadata cannot both claim these fields.
inline bool attach_payload(Json& shell, WriteQuery query) {
  auto* memory = memory_payload(shell);
  if(!memory || memory->contains("context_epoch") || memory->contains("background_handoff_ids") || memory->contains("compaction_receipts")) return false;
  auto values = make_payload(std::move(query));
  for(auto it = values.begin(); it != values.end(); ++it) memory->emplace(it.key(), std::move(it.value()));
  return true;
}
}
