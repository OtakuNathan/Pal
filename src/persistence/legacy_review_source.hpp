#pragma once
#include "pal_native/prompt_ir.hpp"
namespace pal::native_v1::persistence::legacy_review {
// Early durable review records predate workflow_id. Even a damaged old
// record must not let a candidate supply its own authoritative task.
inline bool task_bound(ir::Json const* source) {
  auto kind = source->find("source_kind");
  return kind != source->end() && *kind == "bunshin";
}
}
