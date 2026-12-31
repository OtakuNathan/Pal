#pragma once
#include "review_provider.hpp"
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::bootstrap {
// The grant is selected by the Hub, never by a field in a proposal.
// A staged batch needs the identity only. Commit also needs the live proof port.
struct WorkflowReview {
  std::string issuer;
  port::Owner<ReviewSourceOperation> proof{};
  [[nodiscard]] bool owns(ir::Json const* source) const noexcept {
    if(issuer.empty() || !source || !source->is_object()) return false;
    auto kind = source->find("source_kind");
    return kind != source->end() && *kind == issuer;
  }
  [[nodiscard]] bool admits(std::string_view batch, ir::Json const* source) const noexcept {
    if(!owns(source) || !batch.starts_with(issuer) || batch.size() <= issuer.size() + 1 || batch[issuer.size()] != ':') return false;
    for(auto key : {"task_id", "workflow_id"}) {
      auto it = source->find(key);
      if(it == source->end() || !it->is_string() || *it == "") return false;
    }
    auto dependencies = source->find("source_dependencies");
    return dependencies != source->end() && dependencies->is_object();
  }
};
}
