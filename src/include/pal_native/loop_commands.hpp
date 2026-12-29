#pragma once
#include "transfer.hpp"
#include <lease/lease.hpp>
#include <functional>
#include <type_traits>

namespace pal::native_v1 {
// A loop-affine callback carries only a read lease on its receiver. The
// writer stays with the immovable owner. Only the owner can select a
// command and the command must finish on the same loop before retirement.
// This port does not provide cross-thread synchronization.
template <class Owner> class LoopCommands final {
    using Writer = lease::access::exclusive_access<Owner>;
    Writer writer_;
    class Endpoint final {
        Writer* const writer_;
        friend Owner;
        template <auto Method, class... Args>
            requires std::is_member_function_pointer_v<decltype(Method)>
        auto call(Args... args) const
            noexcept(std::is_nothrow_invocable_v<decltype(Method), Owner*, Args...>) {
            using Result = std::invoke_result_t<decltype(Method), Owner*, Args...>;
            static_assert(!std::is_reference_v<Result> && !std::is_pointer_v<Result>);
            return std::invoke(Method, *writer_->operator->(), transfer::move(args)...);
        }

      public:
        explicit Endpoint(Writer* writer) noexcept : writer_(writer) {}
        Endpoint(Endpoint const&) = delete;
    };
    Endpoint const endpoint_{&writer_};
    lease::access::shared_access<Endpoint const> route_ = lease::access::make_ro(endpoint_);

  public:
    using Route = lease::access::shared_access<Endpoint const>;
    explicit LoopCommands(Writer writer) noexcept : writer_(transfer::move(writer)) {}
    LoopCommands(LoopCommands const&) = delete;
    [[nodiscard]] auto port() const noexcept {
        return route_;
    }
};
}
