#pragma once
#include <memory>
#include <string>

namespace pal::native_v1::memory::swap_facet {
// Only detached provider effects. Neither the job nor its phase crosses
// this boundary; source/candidate identities are rechecked by the owner.
enum class Kind { describe, prepare, replay, lexical, bind };
enum class Code { complete, refused, unconfirmed };
struct Request {
  Kind kind;
  std::string candidate, payload;
};
struct Reply {
  Code code = Code::refused;
  std::string provider, generation, profile, payload, diagnostic;
};
class Operation {
public:
  virtual Reply invoke(Request) noexcept = 0;
  virtual ~Operation() = default;
};
}
