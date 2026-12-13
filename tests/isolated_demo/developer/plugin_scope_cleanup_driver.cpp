#include "../../../experiments/native_core/config/plugin_scope_cleanup.hpp"
#include <cassert>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native plugin scope cleanup fixture requires no exceptions
#endif
namespace c = pal::native_v1::config::plugin_scope_cleanup;
using C = c::Code;
using S = c::State;
using O = c::Outcome;
c::Claim claim(c::Slot slot) {
    return {slot.ticket, slot.token, slot.sequence};
}
int main() {
    c::Owner owner;
    assert(!owner.head().ticket && owner.read().tokens.empty());
    auto one = owner.push(10), two = owner.push(20);
    assert(one.ticket && two.ticket != one.ticket && owner.head().token == 20);
    assert(owner.push(20).code == C::invalid);
    assert(owner.begin(claim(one)).code == C::stale);
    auto step = owner.begin(claim(two));
    assert(step.state == S::Invoking && step.sequence == 1 && step.token == 20);
    assert(owner.push(30).code == C::busy);
    assert(owner.begin(claim(step)).code == C::busy);
    assert(owner.settle({claim(step), O::pending, {}}).code == C::invalid);
    auto waiting = owner.settle({claim(step), O::pending, "pending"});
    assert(waiting.state == S::Waiting && waiting.diagnostic == "pending");
    assert(owner.settlement(claim(step)).state == S::Waiting);
    assert(owner.push(30).code == C::busy);
    step = owner.begin(claim(waiting));
    assert(step.state == S::Checking && step.sequence == 2 && step.token == 20);
    assert(owner.settle({claim(waiting), O::success, {}}).code == C::stale);
    auto failed = owner.settle({claim(step), O::failure, "future failed"});
    assert(failed.state == S::Ready && owner.read().tokens.size() == 2);
    step = owner.begin(claim(failed));
    assert(step.state == S::Invoking && step.sequence == 3);
    auto done = owner.settle({claim(step), O::success, {}});
    assert(done.state == S::Done && owner.settlement(claim(step)).state == S::Done);
    assert(owner.lookup(20).ticket == 0 && owner.head().token == 10);
    step = owner.begin(claim(owner.head()));
    assert(step.state == S::Invoking && step.ticket == one.ticket);
    assert(owner.settle({claim(step), O::success, {}}).state == S::Done);
    assert(!owner.head().ticket && owner.read().tokens.empty());
    auto next = owner.push(30);
    assert(next.ticket > two.ticket && owner.lookup(30).ticket == next.ticket);
    assert(owner.begin(claim(two)).code == C::stale);
}
