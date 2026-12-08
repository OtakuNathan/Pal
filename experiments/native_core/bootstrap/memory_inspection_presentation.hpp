#pragma once
#include "../history/l3_inventory_values.hpp"
#include "pal_native/json_values.hpp"
namespace pal::native_v1::bootstrap::memory_presentation {
namespace l3 = memory::l3_inventory;
using Json = ir::Json;
inline Json inventory(l3::Inventory value) {
  Json errors = Json::array();
  for(auto& row : value.recent)
    errors.push_back(Json{{"embedding_id", std::move(row.embedding)},
                          {"document_id", std::move(row.document)},
                          {"embedding_kind", std::move(row.kind)},
                          {"provider_id", std::move(row.provider)},
                          {"model_name", std::move(row.model)},
                          {"last_error", row.error ? Json(std::move(*row.error)) : Json(nullptr)},
                          {"updated_at", std::move(row.updated_at)}});
  return Json{{"fact_count", value.facts},
              {"case_count", value.cases},
              {"topic_count", value.topics},
              {"embedding_count", value.embeddings},
              {"ready_embeddings", value.ready},
              {"pending_embeddings", value.pending},
              {"stale_embeddings", value.stale},
              {"failed_embeddings", value.failed},
              {"retryable_embeddings", value.retryable()},
              {"recent_embedding_errors", std::move(errors)}};
}
inline Json embedding_identity(l3::EmbeddingIdentity value) {
  return Json{{"provider_id", std::move(value.provider)},
              {"model_name", std::move(value.model)},
              {"model_revision", value.revision ? Json(std::move(*value.revision)) : Json(nullptr)},
              {"text_processing_version", std::move(value.processing)},
              {"configuration_fingerprint", std::move(value.fingerprint)}};
}

}
