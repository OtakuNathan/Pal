#pragma once
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "model_failure.hpp"

namespace pal::native_v1::model::shapes {
// A frame may be gone by the time its failure is reported. Detach the
// diagnostic from both the provider object and the IR reader on failure.
// Successful events never materialize a diagnostic string.
struct DecodeIssue {
  ir::ErrorKind kind;
  std::string diagnostic;
  DecodeIssue(ir::ErrorKind code, std::string text) : kind(code), diagnostic(transfer::move(text)) {}
};
inline DecodeIssue decode_error(std::string_view message) { return {ir::ErrorKind::schema, std::string(message)}; }
using DecodeStatus = std::optional<DecodeIssue>;
template <class T> using DecodeResult = std::variant<T, DecodeIssue>;
inline Failure request_ir_failure(DecodeIssue issue) {
  auto result = failure(FailureKind::invalid_request, Extent::not_submitted, std::exchange(issue.diagnostic, {}));
  result.ir_error.emplace(issue.kind);
  return result;
}
inline Failure protocol_issue(ir::ErrorKind code, std::string text) {
  auto value = failure(FailureKind::protocol, Extent::submitted, transfer::move(text));
  value.ir_error.emplace(code);
  return value;
}
template <class T> DecodeResult<T> from_ir(ir::Result<T> value) {
  if(auto* issue = std::get_if<ir::Error>(&value)) return DecodeIssue{issue->kind, std::string(issue->diagnostic)};
  return std::get<T>(transfer::move(value));
}
}

// Both the IR and wire readers return either a value or a typed issue.
#define PAL_DECODE_REQUIRE(condition, diagnostic)                                                                                                              \
  do {                                                                                                                                                         \
    if(!(condition)) return decode_error(diagnostic);                                                                                                          \
  } while(false)
#define PAL_DECODE_STATUS(expression)                                                                                                                          \
  do {                                                                                                                                                         \
    if(auto issue = (expression)) return DecodeIssue{issue->kind, std::string(issue->diagnostic)};                                                             \
  } while(false)
#define PAL_DECODE_TRY(name, expression)                                                                                                                       \
  auto name##_result = (expression);                                                                                                                           \
  if(auto* issue = std::get_if<1>(&name##_result)) return DecodeIssue{issue->kind, std::string(issue->diagnostic)};                                            \
  auto name = std::get<0>(transfer::move(name##_result))
#define PAL_DECODE_DISCARD(expression)                                                                                                                         \
  do {                                                                                                                                                         \
    auto checked = (expression);                                                                                                                               \
    if(auto* issue = std::get_if<1>(&checked)) return DecodeIssue{issue->kind, std::string(issue->diagnostic)};                                                \
  } while(false)
