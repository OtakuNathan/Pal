#pragma once
#include "../../include/pal_native/transfer.hpp"
#include "model_failure.hpp"
#include "pal_native/json_values.hpp"
#include <cmath>
#include <limits>

namespace pal::native_v1::model::shapes {
template <class T> using ShapeResult = std::variant<T, Failure>;
using ShapeStatus = std::optional<Failure>;
inline Failure unsupported_request(std::string diagnostic) {
    return failure(FailureKind::unsupported, Extent::not_submitted, transfer::move(diagnostic));
}
inline Failure request_ir_failure(ir::ErrorKind code, std::string diagnostic) {
    auto value =
        failure(FailureKind::invalid_request, Extent::not_submitted, transfer::move(diagnostic));
    value.ir_error.emplace(code);
    return value;
}
inline Failure request_ir_failure(ir::Error error) {
    return request_ir_failure(error.kind, std::string(error.diagnostic));
}
using ir::valid_utf8;
using ir::validate_wire_json;
inline ShapeResult<std::string> dump_wire(ir::Json const* value) {
    if (auto error = validate_wire_json(value))
        return request_ir_failure(error->kind, std::string(error->diagnostic));
    return value->dump();
}
}
