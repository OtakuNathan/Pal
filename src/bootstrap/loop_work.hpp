#pragma once
#include "pal_native/transfer.hpp"
#include <functional>
#include <optional>
#include <variant>
#include <utility>
#include <lease/lease.hpp>
#include <uv.h>
namespace pal::native_v1::bootstrap::loop_work {
// The loop owner pins one stable submission endpoint. FF can post a
// libuv request through its port, but cannot extract the loop itself.
class WorkQueue;
using QueuePort = lease::access::shared_access<WorkQueue const>;
class WorkQueue final {
    uv_loop_s* loop_;
    QueuePort port_ = lease::access::make_ro(std::as_const(*this));

  public:
    explicit WorkQueue(uv_loop_s* loop) : loop_(loop) {}
    WorkQueue(WorkQueue const&) = delete;
    WorkQueue& operator=(WorkQueue const&) = delete;
    QueuePort port() const {
        return port_;
    }
    int post(uv_work_s* request, void (*work)(uv_work_s*),
             void (*joined)(uv_work_s*, int)) const noexcept {
        return loop_ ? uv_queue_work(loop_, request, work, joined) : UV_EINVAL;
    }
};
// One stable slot per resident owner. FF copies only the loop-local
// access handle. The callback is extracted before resuming its caller.
template <class T> class Slot final {
    using Reply = std::variant<T, int>;
    using Done = std::function<void(Reply)>;
    std::optional<Done> done_;

  public:
    class Endpoint final {
        Slot* const slot_;

      public:
        explicit Endpoint(Slot* slot) noexcept : slot_(slot) {}
        Endpoint(Endpoint const&) = delete;
        bool reserve(Done done) const {
            if (slot_->done_)
                return false;
            slot_->done_.emplace(transfer::move(done));
            return true;
        }
        void refuse() const {
            slot_->done_.reset();
        }
        void post(Reply reply) const {
            auto done = *std::exchange(slot_->done_, std::nullopt);
            done(transfer::move(reply));
        }
    };

  private:
    Endpoint const endpoint_{this};
    lease::access::shared_access<Endpoint const> route_ = lease::access::make_ro(endpoint_);

  public:
    Slot() = default;
    Slot(Slot const&) = delete;
    Slot& operator=(Slot const&) = delete;
    bool busy() const noexcept {
        return bool(done_);
    }
    [[nodiscard]] auto port() const noexcept {
        return route_;
    }
};
template <class T> using Port = lease::access::shared_access<typename Slot<T>::Endpoint const>;
}
