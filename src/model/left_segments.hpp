#pragma once
#include "pal_native/prompt_ir.hpp"
#include <algorithm>
#include <vector>

namespace pal::native_v1::model {
// Retain the segment pins, never the Lease or a borrowed span. Both cache
// anchors and compaction must visit these in chronological order.
inline std::vector<ir::MessageBatch> left_segments(ir::FrozenLeftRef tail) {
  std::vector<ir::MessageBatch> segments;
  if(tail) segments.reserve(tail->depth());
  while(tail) {
    segments.push_back(tail->segment());
    auto parent = tail->parent();
    std::exchange(tail, transfer::move(parent));
  }
  std::ranges::reverse(segments);
  return segments;
}
}
