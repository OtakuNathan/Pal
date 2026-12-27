#pragma once
#include "pal_native/websocket.hpp"
#include <flow/flow_awaitable.h>
#include <exception>

namespace pal::native_v1::ws {
struct Command {
    Connection::Port connection;
    Action action;
};
struct WaitFailure {
    enum class Kind { admission, cancelled, unexpected, allocation };
    Kind kind;
    Admission admission = Admission::closed;
    std::exception_ptr exception;
    explicit WaitFailure(Admission a) noexcept : kind(Kind::admission), admission(a) {}
    explicit WaitFailure(Kind k) noexcept : kind(k) {}
    explicit WaitFailure(std::exception_ptr e) noexcept
        : kind(Kind::unexpected), exception(transfer::move(e)) {}
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::ws::WaitFailure> {
    static pal::native_v1::ws::WaitFailure make() noexcept {
        return pal::native_v1::ws::WaitFailure(pal::native_v1::ws::WaitFailure::Kind::allocation);
    }
};
template <> struct cancel_error<pal::native_v1::ws::WaitFailure> {
    static pal::native_v1::ws::WaitFailure make(cancel_kind) noexcept {
        return pal::native_v1::ws::WaitFailure(pal::native_v1::ws::WaitFailure::Kind::cancelled);
    }
};
}
namespace pal::native_v1::ws {
class Awaitable final : public flux_foundry::fast_awaitable_base<Awaitable, Result, WaitFailure>,
                        public Receiver {
    using Base = flux_foundry::fast_awaitable_base<Awaitable, Result, WaitFailure>;
    Command command_;

  public:
    using async_result_type = flux_foundry::result_t<Result, WaitFailure>;
    explicit Awaitable(flux_foundry::result_t<Command, WaitFailure> input) noexcept
        : command_(input.has_value() ? transfer::move(input).value() : Command{{}, Open{}}) {}
    bool available() noexcept {
        return bool(command_.connection);
    }
    int submit() noexcept {
        return static_cast<int>(
            available() ? command_.connection.submit(std::exchange(command_.action, Action{Open{}}),
                                                     ReceiverPin::retain_intrusive(this))
                        : Admission::closed);
    }
    WaitFailure make_submit_error(int code) const noexcept {
        return WaitFailure(static_cast<Admission>(code));
    }
    void resume(Result value) noexcept override {
        Base::resume(async_result_type(flux_foundry::value_tag, transfer::move(value)));
    }
};
}
