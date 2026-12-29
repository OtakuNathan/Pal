#pragma once
#include "../../include/pal_native/json_write.hpp"
#include "../../include/pal_native/transfer.hpp"
#include "pal_native/model_types.hpp"

namespace pal::native_v1::model::shapes {
inline Failure failure(FailureKind kind, Extent extent, std::string diagnostic) {
    return {kind, extent, transfer::move(diagnostic), {}, nullptr};
}
inline Failure failure(FailureKind kind, Extent extent) {
    return failure(kind, extent, {});
}
inline Failure failure(FailureKind kind) {
    return failure(kind, Extent::not_submitted);
}
// Parser errors retain their safe typed evidence. A malformed HTTP error
// body is still a provider rejection, not a successful empty detail.
inline Failure ir_protocol_failure(ir::Error const error, Extent extent) {
    auto result = failure(FailureKind::protocol, extent, std::string(error.diagnostic));
    result.ir_error.emplace(error.kind);
    return result;
}
inline Failure ir_protocol_failure(ir::Error error) {
    return ir_protocol_failure(error, Extent::submitted);
}
inline void attach_provider_detail(Failure* failure, ir::Result<ir::Json> detail) {
    if (auto* error = std::get_if<ir::Error>(&detail)) {
        failure->diagnostic.assign(error->diagnostic);
        failure->ir_error.emplace(error->kind);
    } else
        wire_json::replace(&failure->provider_detail, std::get<0>(transfer::move(detail)));
}
// A successful HTTP envelope can still report provider failure. Keep that
// evidence distinct from malformed wire data, including non-stream JSON.
inline Failure provider_failure(ir::Json detail) {
    auto result = failure(FailureKind::provider, Extent::submitted);
    wire_json::replace(&result.provider_detail, transfer::move(detail));
    return result;
}
inline Extent extent(http::SubmissionExtent e) noexcept {
    switch (e) {
    case http::SubmissionExtent::not_connected:
        return Extent::not_submitted;
    case http::SubmissionExtent::headers_received:
        return Extent::submitted;
    default:
        return Extent::unknown;
    }
}
inline Failure lower_failure(http::Failure const f) {
    return failure(FailureKind::transport, extent(f.extent));
}

}
