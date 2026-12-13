#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace pal::native_v1::memory::index_refresh {
// Human configuration request only; not an LLM tool declaration.
struct Request {
    std::optional<std::string> provider;
    std::uint32_t limit = 32;
    bool retry_failed = false;
};
enum class Code { completed, refused, unconfirmed };
struct Receipt {
    Code code = Code::unconfirmed;
    std::string provider, state, diagnostic;
};
struct Binding {
    std::string root, provider, generation;
    bool operator==(Binding const&) const = default;
};
class Operation {
  public:
    virtual Binding binding() const noexcept = 0;
    virtual Receipt invoke(Request) noexcept = 0;
    virtual ~Operation() = default;
};
}
