#pragma once
#include "pal_native/model_host_values.hpp"

namespace pal::native_v1::model::compact {
// Only the model owner knows the wire representation of an opaque result.
// Return the existing detached replay IR value for history publication.
[[nodiscard]] inline ir::Result<ir::Replay> materialize_result(CatalogueResult result) {
    if (!result.output.value || !result.marker.value)
        return ir::Error{ir::ErrorKind::schema, "missing bound compact result"};
    ir::Json payload{{"_pal_compaction", ir::Json::object()}};
    if (auto error = replay::attach_compact_payload(payload, *result.output.value, {},
                                                    result.marker, result.endpoint, result.model))
        return *error;
    return ir::Replay{{result.marker.value->shape},
                      std::move(result.endpoint),
                      std::move(result.model),
                      std::move(payload),
                      {}};
}
}
