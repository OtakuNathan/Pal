#include "memory_swap_work.hpp"
#include <uv.h>
#include <array>
#include <cassert>

namespace {
using namespace pal::native_v1;
namespace work = bootstrap::swap_work;

struct Probe {
    work::Port port;
    mutable std::array<int, 4> seen{};
    mutable unsigned count = 0;
    lease::access::shared_access<Probe const> ticket = lease::access::make_ro(std::as_const(*this));

    work::Done record(unsigned i) const {
        return [owner = ticket, i](work::Receipt receipt) {
            owner->observe(i, transfer::move(receipt));
        };
    }
    void observe(unsigned i, work::Receipt receipt) const {
        assert(i < seen.size() && !seen[i]);
        seen[i] = 1;
        ++count;
        if (i == 0) {
            assert(receipt.work_error == UV_EINVAL);
            assert(work::submit(port, work::Probe{"/dev/null", "test"}, record(1)) ==
                   Enqueue::queued);
        } else if (i == 1) {
            assert(receipt.work_error == UV_EINVAL);
        } else {
            assert(!receipt.work_error && receipt.status &&
                   std::holds_alternative<memory::l3_inventory::Fault>(*receipt.status));
        }
    }
};

void exercise_lane() {
    work::Lane rejected(nullptr);
    Probe invalid{rejected.port()};
    assert(work::submit(invalid.port, work::Probe{"/dev/null", "test"}, {}) == Enqueue::invalid);
    assert(work::submit(invalid.port, work::Probe{"/dev/null", "test"}, invalid.record(0)) ==
           Enqueue::queued);
    assert(invalid.count == 2);
    uv_loop_t loop{};
    assert(!uv_loop_init(&loop));
    {
        work::Lane lane(&loop);
        Probe joined{lane.port()};
        for (unsigned i = 2; i < 4; ++i)
            assert(work::submit(joined.port, work::Probe{"/dev/null", "test"}, joined.record(i)) ==
                   Enqueue::queued);
        assert(joined.count == 0);
        assert(!uv_run(&loop, UV_RUN_DEFAULT));
        assert(joined.count == 2);
    }
    assert(!uv_loop_close(&loop));
}

void exercise_registry() {
    bootstrap::LoopCallbacks<std::function<int()>> callbacks;
    auto first = callbacks.reserve([] { return 1; });
    auto middle = callbacks.reserve([] { return 2; });
    auto last = callbacks.reserve([] { return 3; });
    assert(first && middle && last && callbacks.busy());
    assert(callbacks.take(middle)() == 2);
    assert(callbacks.take(first)() == 1);
    assert(callbacks.take(last)() == 3);
    assert(!callbacks.busy());
}
}
int main() {
    exercise_registry();
    exercise_lane();
}
