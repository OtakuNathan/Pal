#pragma once
#include "../include/pal_native/transfer.hpp"
#include "installed_plugin_registry.hpp"
#include "pal_native/resident.hpp"
#include <functional>
#include <lease/lease.hpp>

struct uv_loop_s;
struct uv_work_s;
namespace pal::native_v1::bootstrap::plugin_inventory_work {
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
  QueuePort port() const { return port_; }
  int post(uv_work_s* request, void (*work)(uv_work_s*), void (*joined)(uv_work_s*, int)) const noexcept;
};
using Done = std::function<void(InstalledRegistryObservation)>;
// One stable slot per resident owner. FF copies only the loop-local
// access handle. The callback is extracted before resuming its caller.
template <class T> class Slot final {
  using Reply = std::variant<T, int>;
  mutable std::optional<std::function<void(Reply)>> done_;

public:
  Slot() = default;
  Slot(Slot const&) = delete;
  Slot& operator=(Slot const&) = delete;
  bool busy() const noexcept { return bool(done_); }
  bool reserve(std::function<void(Reply)> done) const {
    if(done_) return false;
    done_.emplace(transfer::move(done));
    return true;
  }
  void refuse() const { done_.reset(); }
  void post(Reply reply) const {
    auto done = *std::exchange(done_, std::nullopt);
    done(transfer::move(reply));
  }
};
template <class T> using Port = lease::access::shared_access<Slot<T> const>;
using InventorySlot = Slot<InstalledRegistryObservation>;
Enqueue submit(QueuePort, Port<InstalledRegistryObservation>, std::string root, Done) noexcept;
}
