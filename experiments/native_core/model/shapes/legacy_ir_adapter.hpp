#pragma once
#include "pal_native/prompt_ir.hpp"
#include <stdexcept>

// Temporary compatibility boundary for the pre-existing throwing shape
// decoders. The core IR never throws. Delete this adapter when nested
// shape decoders have migrated to explicit terminal outcomes.
namespace pal::native_v1::ir {
struct SchemaError : std::invalid_argument {
  using std::invalid_argument::invalid_argument;
  std::optional<ErrorKind> ir_kind;
  explicit SchemaError(Error error) : std::invalid_argument(std::string(error.diagnostic)), ir_kind(error.kind) {}
};
}
namespace pal::native_v1::model::shapes {
template <class T> T legacy_ir_value(ir::Result<T> result) {
  if(auto* error = std::get_if<ir::Error>(&result)) throw ir::SchemaError(*error);
  return std::get<0>(std::move(result));
}
}
