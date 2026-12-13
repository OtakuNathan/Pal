#include "../../../experiments/native_core/config/plugin_cleanup.hpp"
#include <cassert>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native plugin cleanup fixture requires no exceptions
#endif
namespace c = pal::native_v1::config::plugin_cleanup;
using C = c::Code;
using S = c::State;
using E = c::Event;
int main() {
    c::Owner owner;
    assert(owner.observe().state == S::Available && !owner.observe().started);
    assert(owner.apply({E::Release, {}, false}).code == C::invalid);
    assert(owner.apply({E::Failure, {}, false}).code == C::invalid);
    assert(owner.apply({E::Begin, {"not an error event"}, false}).code == C::invalid);
    assert(owner.apply({E::Failure, {"first", "second"}, false}).state == S::Retiring);
    assert(owner.observe().started && owner.observe().errors.size() == 2);
    assert(owner.apply({E::Begin, {}, false}).errors.size() == 2);
    assert(owner.apply({E::Failure, {"retry"}, false}).errors[0] == "retry");
    auto closed = owner.apply({E::Release, {}, true});
    assert(closed.state == S::ReleasedRetired && closed.started && closed.released &&
           closed.errors[0] == "retry");
    assert(owner.apply({E::Failure, {"late"}, false}).code == C::illegal);
    assert(owner.observe().errors[0] == "retry");
    c::Owner rollback;
    auto done = rollback.apply({E::Release, {}, true});
    assert(done.state == S::ReleasedAvailable && !done.started && done.released);
    assert(rollback.apply({E::Begin, {}, false}).code == C::illegal);
}
