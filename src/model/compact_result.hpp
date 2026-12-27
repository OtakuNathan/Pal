#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_host_values.hpp"

namespace pal::native_v1::model::compact {
// Rebuild the replay envelope against its expected route. The marker and
// output remain pinned throughout construction, including on rejection.
struct CompactEnvelope {
    ir::Json payload{{"_pal_compaction", ir::Json::object()}};
    [[nodiscard]] ir::Status attach(replay::CompactMarkerPin pin, replay::CompactOutputPin body,
                                    std::string_view endpoint, std::string_view model) {
        return replay::attach_compact_payload(&payload, body.value.get(), {}, transfer::move(pin),
                                              endpoint, model);
    }
};

// Only the model owner knows the wire representation of an opaque result.
// Return the existing detached replay IR value for history publication.
[[nodiscard]] inline ir::Result<ir::Replay> materialize_result(CatalogueResult result) {
    if (!result.output.value || !result.marker.value)
        return ir::Error{ir::ErrorKind::schema, "missing bound compact result"};
    CompactEnvelope envelope;
    if (auto error = envelope.attach(result.marker, result.output, result.endpoint, result.model))
        return *error;
    return ir::Replay{{result.marker.value->shape},
                      std::exchange(result.endpoint, {}),
                      std::exchange(result.model, {}),
                      transfer::move(envelope).payload,
                      {}};
}
}
