#pragma once
#include "storage/owner.hpp"
#include <exception>

namespace pal::native_v1::port {
// The caller pins the defining image until retirement. One allocation owns
// both the dispatch header and the concrete implementation. The table and
// destruction thunk are instantiated together in that same image.
template <class Api> struct Release {
  void operator()(Api* instance) const noexcept { instance->ops_->destroy(instance); }
};
template <class Api> using Owner = std::unique_ptr<Api, Release<Api>>;

template <class Api, class Impl, class Box> class Methods {
  friend Box;
  // A pointer to the concrete member determines the exact argument,
  // result, const and noexcept contract. Only the receiver is erased.

  template <auto Member, class R, bool Safe, class... Args> static consteval auto adapt(R (Impl::*)(Args...) noexcept(Safe)) {
    return +[](Api* self, Args... args) noexcept(Safe) -> R {
      if constexpr((std::is_trivially_copyable_v<Args> && ...)) return (Box::get(self)->*Member)(args...);
      else return (Box::get(self)->*Member)(transfer::move(args)...);
    };
  }
  template <auto Member, class R, bool Safe, class... Args> static consteval auto adapt(R (Impl::*)(Args...) const noexcept(Safe)) {
    return +[](Api const* self, Args... args) noexcept(Safe) -> R {
      if constexpr((std::is_trivially_copyable_v<Args> && ...)) return (Box::get(self)->*Member)(args...);
      else return (Box::get(self)->*Member)(transfer::move(args)...);
    };
  }
  template <auto Member> static consteval auto method() { return adapt<Member>(Member); }
};
// Embed this slot when a stable owner already exists before publication.
// Admission transfers the unique owner to the slot without moving the
// object or creating another allocation. Only the matching table can retire it.
template <class Api, class Impl> class Member final : public Api {
  Impl* const owner_;
  friend Api;
  friend class Methods<Api, Impl, Member>;
  using Target = Impl;
  static Impl* get(Api* self) noexcept { return static_cast<Member*>(self)->owner_; }
  static Impl const* get(Api const* self) noexcept { return static_cast<Member const*>(self)->owner_; }
  template <auto Fn> static consteval auto method() { return Methods<Api, Impl, Member>::template method<Fn>(); }
  static auto table() noexcept {
    static constexpr auto ops = Api::template bind<Member>();
    return &ops;
  }
  static void destroy(Api* self) noexcept { std::unique_ptr<Impl> retired(get(self)); }

public:
  explicit Member(Impl* owner) noexcept : Api(table()), owner_(owner) {}
  Member(Member const&) = delete;
  Member& operator=(Member const&) = delete;
  template <Member Impl::* Field> [[nodiscard]] static Owner<Api> take(std::unique_ptr<Impl> owner) noexcept {
    static_assert(Field != nullptr);
    if(!owner) return {};
    if((owner.get()->*Field).owner_ != owner.get()) std::terminate();
    return Owner<Api>(&(owner.release()->*Field));
  }
};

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
  friend class Methods<Api, Impl, Instance>;
  using Target = Impl;
  template <auto Fn> static consteval auto method() { return Methods<Api, Impl, Instance>::template method<Fn>(); }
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
