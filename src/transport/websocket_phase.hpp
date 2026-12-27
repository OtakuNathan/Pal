#pragma once
#include <functional>
#define SM_DEF "websocket_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::ws::phase_detail {

// This object owns the phase; callers cannot assign a state. Guards are
// payload checks, not socket effects. Dispatch never invokes libcurl,
// libuv, a receiver, or any other reentrant operation.
struct ConnectionPhase final : jacquard::WebSocketPhase::Machine<ConnectionPhase> {
    struct UpgradeEvidence {
        static constexpr Event event = Event::UpgradeVerified;
        bool curl_ok;
        unsigned status;
        bool active_socket;
        bool attached;
    };
    template <Event E>
    using payload_type = std::conditional_t<E == Event::UpgradeVerified, UpgradeEvidence, void>;

    // The pinned Jacquard hook ABI always supplies the machine. This
    // synchronous adapter never retains the borrow. Evidence is a value.
    struct Rules {
        using Self = std::reference_wrapper<ConnectionPhase const>;
        constexpr bool operator()(guard_t<State::Upgrading, Event::UpgradeVerified, State::Open>,
                                  Self, UpgradeEvidence e) const noexcept {
            return e.curl_ok && e.status == 101 && e.active_socket && e.attached;
        }
        template <State F, Event E, State T>
        constexpr jacquard::always_true_t operator()(guard_t<F, E, T>, Self) const noexcept {
            return {};
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::no_hook>;
    ConnectionPhase() = default;
    ConnectionPhase(ConnectionPhase const&) = delete;
    ConnectionPhase& operator=(ConnectionPhase const&) = delete;
};
static_assert(ConnectionPhase::validate_rulebook());

// A detach is legal in every phase, and every non-Stopping phase can
// stop. Check these no-fail lifecycle obligations in the generated table.
constexpr bool total_cleanup_relation() noexcept {
    using D = jacquard::WebSocketPhase;
    for (std::size_t i = 0; i < D::NS; ++i) {
        auto state = static_cast<D::State>(i);
        bool detach = false, stop = false;
        for (auto edge : D::Tab::kEdges) {
            if (edge.from != state)
                continue;
            if (edge.event == D::Event::Detach)
                detach = edge.to ==
                         (state == D::State::Stopping ? D::State::Stopping : D::State::Closed);
            if (edge.event == D::Event::Stop)
                stop = edge.to == D::State::Stopping;
        }
        if (!detach || stop != (state != D::State::Stopping))
            return false;
    }
    return true;
}
static_assert(total_cleanup_relation());
} // namespace pal::native_v1::ws::phase_detail
