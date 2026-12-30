#pragma once
#include <functional>

#define SM_DEF "tool_delivery_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::execution {
struct ToolDelivery final : jacquard::ToolDeliveryPhase::Machine<ToolDelivery> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>,
                                  std::reference_wrapper<ToolDelivery const>) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
    [[nodiscard]] bool commit() noexcept {
        return dispatch<Event::StartCommit>();
    }
    [[nodiscard]] bool abort() noexcept {
        return dispatch<Event::StartAbort>();
    }
    [[nodiscard]] bool acknowledge() noexcept {
        return dispatch<Event::StartAck>();
    }
    [[nodiscard]] bool complete(bool ok) noexcept {
        return ok ? dispatch<Event::Accept>() : dispatch<Event::Refuse>();
    }
};
static_assert(ToolDelivery::validate_rulebook());
}
