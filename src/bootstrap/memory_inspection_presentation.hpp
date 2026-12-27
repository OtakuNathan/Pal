#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "../history/l3_inventory_record.hpp"
#include "pal_native/json_values.hpp"
namespace pal::native_v1::bootstrap::memory_presentation {
namespace l3 = memory::l3_inventory;
using Json = ir::Json;
inline Json inventory(l3::Inventory value) {
    return l3::inventory_record(transfer::move(value));
}
inline Json embedding_identity(l3::EmbeddingIdentity value) {
    return Json{{"provider_id", std::exchange(value.provider, {})},
                {"model_name", std::exchange(value.model, {})},
                {"model_revision",
                 value.revision ? Json(std::exchange(*value.revision, {})) : Json(nullptr)},
                {"text_processing_version", std::exchange(value.processing, {})},
                {"configuration_fingerprint", transfer::move(value).fingerprint}};
}

}
