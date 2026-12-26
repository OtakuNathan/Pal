#pragma once
#include "../include/pal_native/transfer.hpp"
#include <lease/lease.hpp>
#include <functional>
#include <ranges>
#include <type_traits>
#include <utility>

namespace pal::native_v1::execution {
// A stable, uniquely owned value and its only write authority. This cell is
// immovable because Lease borrows an address; it is itself uniquely owned by
// an FF lane. The access token is destroyed before the value. No access is
// exposed to the Python/Portal caller or permitted to cross a suspension.
template <class T> class OwnerCell {
  T value_;
  lease::access::exclusive_access<T> writer_;
  template <class R> struct ReferenceWrapper : std::false_type {};
  template <class R> struct ReferenceWrapper<std::reference_wrapper<R>> : std::true_type {};
  template <class R>
  static constexpr bool owning_result = !std::is_reference_v<R> && !std::is_pointer_v<R> && !std::ranges::borrowed_range<R> && !ReferenceWrapper<R>::value;

  // A synchronous command can take its borrow by value. The immovable
  // argument pins the Lease for exactly this call, without exposing a
  // copyable reader or a movable write arrow to the command.
  template <class Handle> class Scope {
    Handle held_;

  public:
    explicit Scope(Handle held) : held_(transfer::move(held)) {}
    Scope(Scope const&) = delete;
    Scope(Scope&&) = delete;
    Scope& operator=(Scope const&) = delete;
    Scope& operator=(Scope&&) = delete;
    auto operator->() const noexcept { return held_.operator->(); }
    auto get() const noexcept { return held_.operator->(); }
  };
  using Reader = decltype(writer_.borrow_ro());
  using Writer = decltype(writer_.operator->());
  template <class F, class Grant>
  static constexpr bool scoped_command = requires(F fn) { requires owning_result<decltype(fn(Scope<Grant>(std::declval<Grant>())))>; };

public:
  template <class... Args> explicit OwnerCell(Args... args) : value_(transfer::move(args)...), writer_(lease::access::make_rw(value_)) {}
  OwnerCell(OwnerCell const&) = delete;
  OwnerCell& operator=(OwnerCell const&) = delete;
  OwnerCell(OwnerCell&&) = delete;
  OwnerCell& operator=(OwnerCell&&) = delete;
  // Dispatch one owning command within a single scoped arrow expression.
  // Neither the value nor its authority leaves this lane.
  template <class Command> auto query(Command command) const {
    auto access = writer_.borrow_ro();
    static_assert(owning_result<decltype(access->query(std::declval<Command>()))>);
    return access->query(transfer::move(command));
  }
  template <class Command> auto apply(Command command) {
    static_assert(owning_result<decltype(writer_->apply(std::declval<Command>()))>);
    return writer_->apply(transfer::move(command));
  }
  template <class F>
    requires scoped_command<F, Reader>
  auto inspect(F command) const {
    return command(Scope<Reader>(writer_.borrow_ro()));
  }
  template <class F>
    requires scoped_command<F, Writer>
  auto modify(F command) {
    return command(Scope<Writer>(writer_.operator->()));
  }
  template <class F>
    requires(std::invocable<F, T const&> && owning_result<std::invoke_result_t<F, T const&>>)
  auto read(F fn) const {
    auto access = writer_.borrow_ro();
    return access.read(transfer::move(fn));
  }
  template <class F>
    requires(std::invocable<F, T&> && owning_result<std::invoke_result_t<F, T&>>)
  auto write(F fn) {
    return writer_.write(transfer::move(fn));
  }
};
}
