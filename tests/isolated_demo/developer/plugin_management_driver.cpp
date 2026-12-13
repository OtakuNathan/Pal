#include "../../../experiments/native_core/config/plugin_management.hpp"
#include <cassert>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native plugin management fixture requires no exceptions
#endif
namespace m = pal::native_v1::config::plugin_management;
namespace a = pal::native_v1::config::plugin_attach;
using A = m::Action;
using R = m::Result;
using S = m::Status;
using C = m::Code;
using M = m::Mode;
using P = m::Source;
int main() {
    m::Owner owner;
    auto facts = m::Facts{P::first_party, false, true, true, true, false, false};
    auto step = owner.begin({1, M::attach, "p", facts});
    assert(step.detail.result == R::preserved && step.status == S::ok);
    assert(owner.close(step.ticket) == C::ok);
    facts.enabled = false;
    step = owner.begin({2, M::attach, "p", facts});
    assert(step.detail.result == R::disabled && step.status == S::forbidden);
    assert(owner.close(step.ticket) == C::ok);
    facts.enabled = true;
    step = owner.begin({3, M::reload, "p", facts});
    auto settle = [&](m::Payload payload) {
        auto before = step;
        step = owner.settle(
            {before.ticket, before.sequence, before.action, before.target, std::move(payload)});
        assert(step.code == C::ok && step.ticket == before.ticket &&
               step.sequence == before.sequence + 1);
    };
    assert(step.action == A::detach);
    settle(a::CallbackReceipt{S::error, "fixture"});
    assert(step.detail.result == R::detach_refused && step.status == S::error);
    assert(owner.close(step.ticket) == C::ok);
    facts.generation = false;
    facts.rollback = true;
    facts.attached = false;
    step = owner.begin({4, M::reload, "p", facts});
    settle(a::CallbackReceipt{S::ok, {}});
    assert(step.action == A::probe_generation);
    settle(m::Fact{false});
    assert(step.action == A::attach);
    settle(a::CallbackReceipt{S::ok, {}});
    assert(step.detail.result == R::operation && step.status == S::ok);
    assert(owner.close(step.ticket) == C::ok);
    facts.rollback = false;
    facts.enabled = false;
    facts.previously_disabled = true;
    step = owner.begin({5, M::enable, "p", facts});
    assert(step.action == A::stage_enable);
    assert(owner.close(step.ticket) == C::unavailable);
    assert(owner.settle({step.ticket, step.sequence + 1, step.action, "p", m::Fact{true}}).code ==
           C::stale);
    settle(m::Fact{true});
    assert(step.action == A::attach && owner.close(step.ticket) == C::unavailable);
    settle(a::CallbackReceipt{S::error, "fixture"});
    assert(step.action == A::restore_enable && !step.detail.previous_enabled &&
           step.detail.previously_disabled);
    settle(m::Fact{true});
    assert(step.detail.result == R::operation && step.status == S::error);
    assert(owner.close(step.ticket) == C::ok);
    step = owner.begin({6, M::enable, "p", facts});
    settle(m::Fact{true});
    settle(a::CallbackReceipt{S::ok, {}});
    assert(step.action == A::commit_enable && owner.close(step.ticket) == C::unavailable);
    settle(m::Fact{true});
    assert(step.detail.result == R::operation && step.status == S::ok);
    assert(owner.close(step.ticket) == C::ok);
    for (auto mode : {M::enable, M::disable}) {
        step = owner.begin({10, mode, "p", facts});
        if (mode == M::enable) {
            assert(owner
                       .settle({step.ticket, step.sequence, step.action, step.target,
                                m::WriteRejected{"invalid"}})
                       .code == C::invalid);
            settle(m::Fact{true});
            settle(a::CallbackReceipt{S::ok, {}});
        }
        assert(step.action == (mode == M::enable ? A::commit_enable : A::disable_write));
        assert(owner.close(step.ticket) == C::unavailable);
        settle(m::WriteRejected{"write rolled back"});
        assert(step.action == A::done && step.status == S::error &&
               step.detail.result == R::write_rejected && step.diagnostic == "write rolled back");
        assert(owner.close(step.ticket) == C::ok);
    }
    facts.source = P::third_party;
    step = owner.begin({7, M::enable, "p", facts});
    settle(m::Fact{true});
    settle(a::CallbackReceipt{S::error, {}});
    settle(m::Fact{false});
    assert(step.detail.result == R::restore_failed && step.status == S::error &&
           !step.diagnostic.empty());
    assert(owner.close(step.ticket) == C::ok);
    facts.generation = true;
    step = owner.begin({8, M::disable, "p", facts});
    assert(step.action == A::detach);
    settle(a::CallbackReceipt{S::ok, {}});
    assert(step.action == A::disable_write);
    settle(m::Fact{true});
    assert(step.detail.result == R::disabled_written && step.status == S::ok);
    assert(owner.close(step.ticket) == C::ok);
    facts.removal = true;
    step = owner.begin({9, M::enable, "p", facts});
    assert(step.detail.result == R::removal_pending);
    assert(owner.close(step.ticket) == C::ok && owner.active() == 0);
}
