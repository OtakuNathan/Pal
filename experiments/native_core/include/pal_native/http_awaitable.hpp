#pragma once
#include "pal_native/http.hpp"
#include <flow/flow_awaitable.h>
#include <exception>

namespace pal::native_v1::http {
struct Pull { Pool* pool; RequestId id; };
struct NextFailure {
    enum class Kind { admission, cancelled, unexpected };
    Kind kind;
    NextAdmission admission = NextAdmission::closed;
    std::exception_ptr exception;
    explicit NextFailure(NextAdmission value) noexcept : kind(Kind::admission), admission(value) {}
    explicit NextFailure(Kind value) noexcept : kind(value) {}
    explicit NextFailure(std::exception_ptr value) noexcept : kind(Kind::unexpected), exception(std::move(value)) {}
};
}
namespace flux_foundry {
template<> struct cancel_error<pal::native_v1::http::NextFailure> {
    static pal::native_v1::http::NextFailure make(cancel_kind) noexcept {
        return pal::native_v1::http::NextFailure(pal::native_v1::http::NextFailure::Kind::cancelled);
    }
};
}
namespace pal::native_v1::http {
// One pooled continuation for one observation. Request cancellation belongs
// to the pool owner (cancel(id)); it delivers Cancelled to the outstanding pull.
class NextAwaitable final :
    public flux_foundry::fast_awaitable_base<NextAwaitable, Observation, NextFailure>,
    public Receiver {
    using Base = flux_foundry::fast_awaitable_base<NextAwaitable, Observation, NextFailure>;
    Pull pull_;
public:
    using async_result_type = flux_foundry::result_t<Observation, NextFailure>;
    explicit NextAwaitable(flux_foundry::result_t<Pull, NextFailure>&& in) noexcept
        : pull_(in.has_value() ? in.value() : Pull{nullptr,RequestId{0}}) {}
    bool available() noexcept { return pull_.pool != nullptr; }
    int submit() noexcept {
        return static_cast<int>(available() ? pull_.pool->next(pull_.id, *this) : NextAdmission::unknown);
    }
    NextFailure make_submit_error(int code) const noexcept { return NextFailure(static_cast<NextAdmission>(code)); }
    void resume(Observation&& value) noexcept override {
        Base::resume(async_result_type(flux_foundry::value_tag, std::move(value)));
    }
};
}
