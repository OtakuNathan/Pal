#pragma once
#include "bridge_pin.hpp"
#include "pal_native/http.hpp"
#include "pal_native/resident.hpp"
#include <memory>

namespace pal::native_v1::http {

// Transitional owner/worker port. The blocking calls are ONLY for external
// compatibility workers; the native owner uses Pool/NextAwaitable directly.
// No provider knowledge and no second network executor.
struct PoolId {
    std::uint64_t value;
};
class Bridge final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::LoopService, Bridge> service_slot_{this};

  public:
    [[nodiscard]] auto bind_service() {
        return service_slot_.bind_service();
    }
    Bridge() : Bridge(16, 8) {}
    explicit Bridge(std::size_t pools) : Bridge(pools, 8) {}
    Bridge(std::size_t pools, std::size_t exchanges);
    ~Bridge();
    Bridge(Bridge const&) = delete;
    Bridge& operator=(Bridge const&) = delete;
    bool attach(uv_loop_s*) noexcept;
    void shutdown() noexcept;
    bool await_ready() noexcept;
    std::optional<PoolId> open_pool() noexcept {
        return open_pool(ProxyPolicy::environment, {});
    }
    std::optional<PoolId> open_pool(ProxyPolicy policy) noexcept {
        return open_pool(policy, {});
    }
    std::optional<PoolId> open_pool(ProxyPolicy, std::optional<std::string> ca) noexcept;
    Admission submit(PoolId, Request) noexcept;
    Observation next(RequestId) noexcept;
    bool cancel(RequestId) noexcept;
    bool close_request(RequestId) noexcept;
    bool retire(PoolId) noexcept;

  private:
    struct State;
    using Pin = transport_detail::BridgePin<State>;
    Pin state_;
};
}
