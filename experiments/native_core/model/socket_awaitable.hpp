#pragma once
#include "pal_native/model_types.hpp"
#include "pal_native/websocket_awaitable.hpp"

namespace pal::native_v1::model {
// Submission access lives only until the lower action is admitted. The FF
// frame then retains its intrusive receiver; no connection borrow survives
// the suspension. The owner can detach independently while it is pending.
struct SocketCommand {
    lease::access::exclusive_access<SocketIo> socket;
    ws::Action action;
};
class SocketAwaitable final
    : public flux_foundry::fast_awaitable_base<SocketAwaitable, ws::Result, ws::WaitFailure>,
      public ws::Receiver {
    using Base = flux_foundry::fast_awaitable_base<SocketAwaitable, ws::Result, ws::WaitFailure>;
    std::optional<SocketCommand> command_;

  public:
    using async_result_type = flux_foundry::result_t<ws::Result, ws::WaitFailure>;
    explicit SocketAwaitable(
        flux_foundry::result_t<SocketCommand, ws::WaitFailure>&& input) noexcept {
        if (input.has_value())
            command_.emplace(std::move(input).value());
    }
    bool available() noexcept {
        return command_.has_value();
    }
    int submit() noexcept {
        if (!command_)
            return static_cast<int>(ws::Admission::closed);
        auto command = std::move(*command_);
        command_.reset();
        return static_cast<int>(command.socket.write(
            [this, action = std::move(command.action)](auto& socket) mutable noexcept {
                return socket.submit(std::move(action), ws::ReceiverPin::retain_intrusive(*this));
            }));
    }
    ws::WaitFailure make_submit_error(int code) const noexcept {
        return ws::WaitFailure(static_cast<ws::Admission>(code));
    }
    void resume(ws::Result&& value) noexcept override {
        Base::resume(async_result_type(flux_foundry::value_tag, std::move(value)));
    }
};
}
