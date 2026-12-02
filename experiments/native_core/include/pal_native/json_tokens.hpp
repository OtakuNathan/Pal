#pragma once
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::ir {
// Synchronous token consumer, independent of the scanner implementation.
// A string token transfers its owning value; sinks may move it into their
// typed record. No scanner storage, views or callbacks escape scan_json.
class JsonTokenSink {
public:
  using string_t = std::string;
  using number_integer_t = std::int64_t;
  using number_unsigned_t = std::uint64_t;
  using number_float_t = double;
  virtual bool null() = 0;
  virtual bool boolean(bool) = 0;
  virtual bool number_integer(number_integer_t) = 0;
  virtual bool number_unsigned(number_unsigned_t) = 0;
  virtual bool number_float(number_float_t, string_t const& lexical) = 0;
  virtual bool string(string_t&) = 0;
  virtual bool start_object(std::size_t) = 0;
  virtual bool key(string_t&) = 0;
  virtual bool end_object() = 0;
  virtual bool start_array(std::size_t) = 0;
  virtual bool end_array() = 0;
  // A refused token supplies its exact failure kind. The scanner returns a
  // syntax error for a lexical/grammar failure without sink refusal.
  virtual Status error() const noexcept = 0;
  virtual ~JsonTokenSink() = default;
};
// The current implementation is scalar. A future SIMD scanner must produce
// the same token grammar, validation, and owning values.
[[nodiscard]] Status scan_json(std::string_view input, JsonTokenSink& sink);
}
