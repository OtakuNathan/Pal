#pragma once
#include "pal_native/http.hpp"
#include <flow/flow_awaitable.h>
#include <exception>

namespace pal::native_v1::http {
struct Pull {
    Pool* pool;
    RequestId id;
};
struct NextFailure {
    enum class Kind { admission, cancelled, allocation, unexpected };
    Kind kind;
    NextAdmission admission = NextAdmission::closed;
    std::exception_ptr exception;
    explicit NextFailure(NextAdmission value) noexcept : kind(Kind::admission), admission(value) {}
    explicit NextFailure(Kind value) noexcept : kind(value) {}
    explicit NextFailure(std::exception_ptr value) noexcept
        : kind(Kind::unexpected), exception(transfer::move(value)) {}
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::http::NextFailure> {
    static pal::native_v1::http::NextFailure make() noexcept {
        return pal::native_v1::http::NextFailure(
            pal::native_v1::http::NextFailure::Kind::allocation);
    }
};
template <> struct cancel_error<pal::native_v1::http::NextFailure> {
    static pal::native_v1::http::NextFailure make(cancel_kind) noexcept {
        return pal::native_v1::http::NextFailure(
            pal::native_v1::http::NextFailure::Kind::cancelled);
    }
};
}
namespace pal::native_v1::http {
// One pooled continuation for one observation. Request cancellation belongs
// to the pool owner (cancel(id)); it delivers Cancelled to the outstanding pull.
class NextAwaitable final
    : public flux_foundry::fast_awaitable_base<NextAwaitable, Observation, NextFailure>,
      public Receiver {
    using Base = flux_foundry::fast_awaitable_base<NextAwaitable, Observation, NextFailure>;
    Pull pull_;

  public:
    using async_result_type = flux_foundry::result_t<Observation, NextFailure>;
    explicit NextAwaitable(flux_foundry::result_t<Pull, NextFailure> in) noexcept
        : pull_(in.has_value() ? in.value() : Pull{nullptr, RequestId{0}}) {}
    bool available() noexcept {
        return pull_.pool != nullptr;
    }
    int submit() noexcept {
        // The same-loop pool owner outlives its issued receiver. The adapter
        // needs the local ABI address only for the synchronous admission, not
        // while the FF continuation is suspended.
        auto admitted = std::exchange(pull_, Pull{nullptr, RequestId{0}});
        return static_cast<int>(
            admitted.pool ? admitted.pool->next(admitted.id, ReceiverPin::retain_intrusive(this))
                          : NextAdmission::unknown);
    }
    NextFailure make_submit_error(int code) const noexcept {
        return NextFailure(static_cast<NextAdmission>(code));
    }
    void resume(Observation value) noexcept override {
        Base::resume(async_result_type(flux_foundry::value_tag, transfer::move(value)));
    }
};
}
