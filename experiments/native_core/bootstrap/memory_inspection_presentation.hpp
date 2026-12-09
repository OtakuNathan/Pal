#pragma once
#include "../history/l3_inventory_record.hpp"
#include "pal_native/json_values.hpp"
namespace pal::native_v1::bootstrap::memory_presentation {
namespace l3 = memory::l3_inventory;
using Json = ir::Json;
inline Json inventory(l3::Inventory value) { return l3::inventory_record(std::move(value)); }
inline Json embedding_identity(l3::EmbeddingIdentity value) {
  return Json{{"provider_id", std::move(value.provider)},
              {"model_name", std::move(value.model)},
              {"model_revision", value.revision ? Json(std::move(*value.revision)) : Json(nullptr)},
              {"text_processing_version", std::move(value.processing)},
              {"configuration_fingerprint", std::move(value.fingerprint)}};
}

}
