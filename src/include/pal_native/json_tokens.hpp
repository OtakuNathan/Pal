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
    // Exactly one writer for the entire synchronous scan, including the
    // scalar reference path. The sink owns no parser or transport state.
    [[nodiscard]] auto writer() & {
        return lease::access::make_rw(*this);
    }
    virtual bool null() = 0;
    virtual bool boolean(bool) = 0;
    virtual bool number_integer(number_integer_t) = 0;
    virtual bool number_unsigned(number_unsigned_t) = 0;
    virtual bool number_float(number_float_t, std::string_view lexical) = 0;
    virtual bool string(string_t) = 0;
    virtual bool start_object(std::size_t) = 0;
    virtual bool key(string_t) = 0;
    virtual bool end_object() = 0;
    virtual bool start_array(std::size_t) = 0;
    virtual bool end_array() = 0;
    // A refused token supplies its exact failure kind. The scanner returns a
    // syntax error for a lexical/grammar failure without sink refusal.
    virtual Status error() const noexcept = 0;
    virtual ~JsonTokenSink() = default;
};
// The original reference lexer is retained for explicit differential checks.
// The new scalar and vector classifiers share one bounded JSON grammar.
enum class JsonScanMode { reference, scalar, scalar_batch, avx2, avx512, automatic, neon };
[[nodiscard]] bool json_scan_available(JsonScanMode mode) noexcept;
[[nodiscard]] Status scan_json(std::string_view input,
                               lease::access::exclusive_access<JsonTokenSink> sink,
                               JsonScanMode mode);
// Explicit scanner selection for canonical DOM differential verification.
[[nodiscard]] Result<Json> parse_json(std::string_view input, JsonScanMode mode);
[[nodiscard]] Status scan_json(std::string_view input,
                               lease::access::exclusive_access<JsonTokenSink> sink);
// Cold configuration only: decoded member names and exact owning JSON
// value lexemes. Reuses the bounded scanner grammar without converting
// numbers, so opaque discovery data never enters the wire numeric domain.
struct JsonObjectMember {
    std::string key, value;
};
using JsonObjectMembers = std::vector<JsonObjectMember>;
[[nodiscard]] Result<JsonObjectMembers> split_json_object(std::string_view input);
// Same raw numeric domain, with duplicate keys refused at every depth.
// Durable owner records use this without weakening the typed IR decoder.
[[nodiscard]] Result<JsonObjectMembers> split_json_object_strict(std::string_view input);
}
