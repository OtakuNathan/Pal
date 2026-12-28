#pragma once
#include "bridge_pin.hpp"
#include "pal_native/websocket.hpp"
#include "pal_native/resident.hpp"

namespace pal::native_v1::ws {
struct ConnectionId {
    std::uint64_t value;
};
// Bounded compatibility stage. Open is a distinct operation, so cancellation
// can bind the staged handle before any DNS, connection or upgrade begins.
class Bridge final : public LoopService {
  public:
    explicit Bridge(std::size_t capacity = 16);
    ~Bridge() override;
    bool attach(uv_loop_s*) noexcept override;
    void shutdown() noexcept override;
    bool await_ready() noexcept;
    std::optional<ConnectionId> stage(Connect) noexcept;
    Result perform(ConnectionId, Action) noexcept;
    bool cancel(ConnectionId) noexcept;
    bool close(ConnectionId) noexcept;

  private:
    struct State;
    using Pin = transport_detail::BridgePin<State>;
    Pin state_;
};
}
