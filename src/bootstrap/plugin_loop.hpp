#pragma once
#include "../include/pal_native/transfer.hpp"
#include <uv.h>
#include <type_traits>
#include <lease/lease.hpp>
namespace pal::native_v1::bootstrap::sidecar_host {
using Id = std::uint64_t;
class OwnerLoop final {
    Id issued_{};

  public:
    uv_loop_t loop{};
    OwnerLoop() = default;
    OwnerLoop(OwnerLoop const&) = delete;
    class Endpoint final {
        OwnerLoop* const target_;

      public:
        explicit Endpoint(OwnerLoop* target) noexcept : target_(target) {}
        Endpoint(Endpoint const&) = delete;
        Id issue() const noexcept {
            return target_->issued_ == UINT64_MAX ? 0 : ++target_->issued_;
        }
        int init_timer(uv_timer_t* timer) const noexcept {
            return uv_timer_init(&target_->loop, timer);
        }
        // Start libuv work while the owner is borrowed. Completions run on the
        // owner loop and must drain before its teardown.
        template <class Start, class... Args>
        auto submit(Start start, Args... args) const noexcept {
            using Outcome = std::invoke_result_t<Start, uv_loop_t*, Args...>;
            static_assert(std::is_same_v<Outcome, int> || std::is_void_v<Outcome>);
            return start(&target_->loop, transfer::move(args)...);
        }
        Id now() const noexcept {
            return uv_now(&target_->loop);
        }
    };

  private:
    Endpoint const endpoint_{this};
    lease::access::shared_access<Endpoint const> port_ = lease::access::make_ro(endpoint_);

  public:
    [[nodiscard]] auto port() const noexcept {
        return port_;
    }
};
using Loop = lease::access::shared_access<OwnerLoop::Endpoint const>;
}
