#pragma once
#include <cstdint>
#define SM_DEF "tool_completion.inc"
#include <jacquard/atomic_machine.hpp>

namespace pal::native_v1::detail {
// The worker surrenders its exclusive access before submitted(). The reply
// port publishes its result before replied(). Jacquard's acquiring CAS joins
// both producers. The owner checks the release after uv_async_send returns.
class ToolCompletion {
    using Protocol = jacquard::ToolCompletion;
    Protocol::Machine join_;

  public:
    enum class Arrival { waiting, send, duplicate };

    [[nodiscard]] Arrival submitted() noexcept {
        if (join_.Submit())
            return Arrival::waiting;
        return join_.SubmitAfterReply() ? Arrival::send : Arrival::duplicate;
    }
    [[nodiscard]] Arrival replied() noexcept {
        if (join_.Reply())
            return Arrival::waiting;
        return join_.ReplyAfterSubmit() ? Arrival::send : Arrival::duplicate;
    }
    [[nodiscard]] bool send_returned() noexcept {
        return bool(join_.SendReturned());
    }
    [[nodiscard]] bool ready() const noexcept {
        return join_.state() == Protocol::State::Returned;
    }
};
}
