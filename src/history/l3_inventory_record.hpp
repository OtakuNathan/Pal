#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "l3_inventory_values.hpp"
#include "pal_native/json_values.hpp"
namespace pal::native_v1::memory::l3_inventory {
using Json = ir::Json;
inline Json inventory_record(Inventory value) {
  Json errors = Json::array();
  for(auto row = value.recent.begin(); row != value.recent.end(); ++row)
    errors.push_back(Json{{"embedding_id", std::exchange(row->embedding, {})},
                          {"document_id", std::exchange(row->document, {})},
                          {"embedding_kind", std::exchange(row->kind, {})},
                          {"provider_id", std::exchange(row->provider, {})},
                          {"model_name", std::exchange(row->model, {})},
                          {"last_error", row->error ? Json(std::exchange(*row->error, {})) : Json(nullptr)},
                          {"updated_at", std::exchange(row->updated_at, {})}});
  return Json{{"fact_count", value.facts},
              {"case_count", value.cases},
              {"topic_count", value.topics},
              {"embedding_count", value.embeddings},
              {"ready_embeddings", value.ready},
              {"pending_embeddings", value.pending},
              {"stale_embeddings", value.stale},
              {"failed_embeddings", value.failed},
              {"retryable_embeddings", value.retryable()},
              {"recent_embedding_errors", transfer::move(errors)}};
}
}
