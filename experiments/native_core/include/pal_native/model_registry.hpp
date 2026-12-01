#pragma once
#include "pal_native/model_service.hpp"
#include <filesystem>
#include <system_error>

namespace pal::native_v1::model {
// Explicit, trusted prebuilt native modules. Same compiler/stdlib/Portal ABI
// is required; this is not an untrusted plugin sandbox or a remote loader.
enum class RegistryCode {
  ok,
  wrong_owner,
  closed,
  invalid_identity,
  invalid_path,
  open_failed,
  entry_missing,
  abi_mismatch,
  bind_refused,
  bound_with_work,
  missing,
  capacity,
  invariant
};
struct RegistryStatus {
  RegistryCode code = RegistryCode::ok;
  std::error_code system{};
  explicit operator bool() const noexcept { return code == RegistryCode::ok; }
};
template <class T> struct RegistryValue {
  RegistryStatus status{};
  T value{};
  explicit operator bool() const noexcept { return bool(status); }
};
struct RegistryJoin {
  RegistryStatus status{};
  bool joined = false;
  explicit operator bool() const noexcept { return bool(status) && joined; }
};
class Generation;
namespace detail {
std::error_code admission_error(Generation const&, bool new_work) noexcept;
void enter(Generation&) noexcept;
void leave(Generation&) noexcept;
struct CallGuard {
  Generation& generation;
  explicit CallGuard(Generation& g) noexcept : generation(g) { enter(g); }
  ~CallGuard() { leave(generation); }
};
}
// One Portal-erased invocation plus a native lifetime/admission guard. FF's
// concrete invocation adapter consumes this directly: do not allocate a
// second Portal operation state merely to keep the .so pinned.
template <class R> class BoundInvocation final {
  std::shared_ptr<Generation> generation_;
  std::optional<portal::invocation<R>> call_;
  bool new_work_;
  std::error_code refusal_;

public:
  using result_type = R;
  BoundInvocation(std::shared_ptr<Generation> generation, std::optional<portal::invocation<R>> call, bool new_work, std::error_code refusal = {}) noexcept
      : generation_(std::move(generation)), call_(std::move(call)), new_work_(new_work), refusal_(refusal) {}
  BoundInvocation(BoundInvocation&&) noexcept = default;
  BoundInvocation(BoundInvocation const&) = delete;
  // Member order matters: destroy module-owned invocation before the pin.
  template <class Handler> void start(Handler&& handler) && {
    if(refusal_) {
      std::forward<Handler>(handler)(portal::async_result<R>(portal::async_error_tag, refusal_));
      return;
    }
    auto pin = std::move(generation_);
    if(!pin) {
      std::forward<Handler>(handler)(portal::async_result<R>(portal::async_error_tag, std::make_error_code(std::errc::operation_canceled)));
      return;
    }
    auto error = detail::admission_error(*pin, new_work_);
    if(error || !call_) {
      call_.reset();
      if(!error) error = std::make_error_code(std::errc::operation_canceled);
      std::forward<Handler>(handler)(portal::async_result<R>(portal::async_error_tag, error));
      return;
    }
    detail::CallGuard guard(*pin);
    auto call = std::move(*call_);
    call_.reset();
    std::move(call).start([pin, handler = std::forward<Handler>(handler)](portal::async_result<R> result) mutable noexcept {
      detail::CallGuard callback_guard(*pin);
      handler(std::move(result));
    });
  }
};
class BoundService {
  friend class Registry;
  explicit BoundService(RegistryStatus status) : status_(status) {}
  explicit BoundService(std::shared_ptr<Generation> generation) : generation_(std::move(generation)), status_{} {}

public:
  BoundService() = default;
  explicit operator bool() const noexcept { return bool(generation_); }
  [[nodiscard]] RegistryStatus status() const noexcept {
    return !generation_ && status_.code == RegistryCode::ok ? RegistryStatus{RegistryCode::missing} : status_;
  }
#define PAL_MODEL_RPC(Name, Result, Argument, Mode) BoundInvocation<Result> Name(Argument) const;
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
private:
  std::shared_ptr<Generation> generation_;
  RegistryStatus status_{RegistryCode::missing};
};
// Single-owner publication. Old generations remain strongly anchored until
// every service handle, outstanding invocation and stream has joined. Call
// collect_retired only from the owning loop at a quiescent command boundary.
class Registry final {
public:
  Registry();
  ~Registry();
  Registry(Registry const&) = delete;
  Registry& operator=(Registry const&) = delete;
  [[nodiscard]] RegistryStatus publish(std::filesystem::path, EndpointConfig, IoPorts) noexcept;
  [[nodiscard]] BoundService bind(std::string) const noexcept;
  [[nodiscard]] RegistryStatus retire(std::string) noexcept;
  [[nodiscard]] RegistryValue<std::size_t> collect_retired() noexcept;
  [[nodiscard]] RegistryJoin shutdown() noexcept; // joined only after every retired generation drains
  [[nodiscard]] RegistryValue<std::size_t> retired_count() const noexcept;

private:
  struct State;
  std::unique_ptr<State> state_;
};
}
