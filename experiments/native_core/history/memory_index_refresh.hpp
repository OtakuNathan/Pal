#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

struct uv_loop_s;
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
struct Reply {
  virtual void finish(Receipt) noexcept = 0;
  virtual ~Reply() = default;
};
struct Dispatch {
  virtual void start(uv_loop_s&, Request, std::unique_ptr<Reply>) noexcept = 0;
  virtual ~Dispatch() = default;
};
class Operation {
public:
  virtual Binding binding() const noexcept = 0;
  virtual std::unique_ptr<Dispatch> detach() noexcept { return {}; }
  virtual Receipt invoke(Request) noexcept = 0;
  virtual ~Operation() = default;
};
}
