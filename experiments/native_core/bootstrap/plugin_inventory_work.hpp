#pragma once
#include "installed_plugin_registry.hpp"
#include "pal_native/resident.hpp"
#include <functional>
#include <lease/lease.hpp>

struct uv_loop_s;
namespace pal::native_v1::bootstrap::plugin_inventory_work {
using Done = std::function<void(InstalledRegistryObservation)>;
// One stable slot per resident owner. FF copies only the loop-local
// access handle. The callback is extracted before resuming its caller.
template <class T> class Slot final {
    using Reply = std::variant<T, int>;
    mutable std::function<void(Reply)> done_;

  public:
    Slot() = default;
    Slot(Slot const&) = delete;
    Slot& operator=(Slot const&) = delete;
    bool busy() const noexcept {
        return bool(done_);
    }
    bool reserve(std::function<void(Reply)> done) const {
        if (done_)
            return false;
        done_ = std::move(done);
        return true;
    }
    void refuse() const {
        done_ = {};
    }
    void post(Reply reply) const {
        auto done = std::exchange(done_, {});
        done(std::move(reply));
    }
};
template <class T> using Port = lease::access::shared_access<Slot<T> const>;
using InventorySlot = Slot<InstalledRegistryObservation>;
Enqueue submit(uv_loop_s&, Port<InstalledRegistryObservation>, std::string root, Done) noexcept;
}
