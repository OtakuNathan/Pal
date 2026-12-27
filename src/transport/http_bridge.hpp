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
class Bridge final : public LoopService {
  public:
    explicit Bridge(std::size_t pools = 16, std::size_t exchanges = 8);
    ~Bridge() override;
    Bridge(Bridge const&) = delete;
    Bridge& operator=(Bridge const&) = delete;
    bool attach(uv_loop_s*) noexcept override;
    void shutdown() noexcept override;
    bool await_ready() noexcept;
    std::optional<PoolId> open_pool(ProxyPolicy = ProxyPolicy::environment,
                                    std::optional<std::string> ca = {}) noexcept;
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
