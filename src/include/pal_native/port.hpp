#pragma once
#include "storage/owner.hpp"

namespace pal::native_v1::port {
// The caller pins the defining image until retirement. One allocation owns
// both the dispatch header and the concrete implementation. The table and
// destruction thunk are instantiated together in that same image.
template <class Api> struct Release {
  void operator()(Api* instance) const noexcept { instance->ops_->destroy(instance); }
};
template <class Api> using Owner = std::unique_ptr<Api, Release<Api>>;

template <class Api, class Impl> class Instance final : public Api {
  Impl impl_;
  friend Api;
  static auto table() noexcept {
    static constexpr auto ops = Api::template bind<Instance>();
    return &ops;
  }

public:
  template <class... Args> explicit Instance(Args... args) : Api(table()), impl_(transfer::move(args)...) {}

private:
  static Impl* get(Api* self) noexcept { return &static_cast<Instance*>(self)->impl_; }
  static Impl const* get(Api const* self) noexcept { return &static_cast<Instance const*>(self)->impl_; }
  // A pointer to the concrete member determines the exact argument,
  // result, const and noexcept contract. Only the receiver is erased.
  using Target = Impl;
  template <auto Member, class R, bool Safe, class... Args> static consteval auto adapt(R (Impl::*)(Args...) noexcept(Safe)) {
    return +[](Api* self, Args... args) noexcept(Safe) -> R { return (get(self)->*Member)(transfer::move(args)...); };
  }
  template <auto Member, class R, bool Safe, class... Args> static consteval auto adapt(R (Impl::*)(Args...) const noexcept(Safe)) {
    return +[](Api const* self, Args... args) noexcept(Safe) -> R { return (get(self)->*Member)(transfer::move(args)...); };
  }
  template <auto Member> static consteval auto method() { return adapt<Member>(Member); }
  static void destroy(Api* self) noexcept { std::unique_ptr<Instance> retired(static_cast<Instance*>(self)); }
};
template <class Api, class Impl, class... Args> [[nodiscard]] Owner<Api> create(Args... args) noexcept {
  return Owner<Api>(storage::try_owner<Instance<Api, Impl>>(transfer::move(args)...).release());
}
// Use create for fallible admission. Existing fail-stop owners retain the
// allocation contract of make_unique, including constructor failures.
template <class Api, class Impl, class... Args> [[nodiscard]] Owner<Api> make(Args... args) {
  return Owner<Api>(std::make_unique<Instance<Api, Impl>>(transfer::move(args)...).release());
}
}
