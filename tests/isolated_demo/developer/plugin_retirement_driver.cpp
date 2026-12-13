#include "../../../experiments/native_core/config/plugin_retirement.hpp"
#include <cassert>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native plugin retirement fixture requires no exceptions
#endif
namespace r = pal::native_v1::config::plugin_retirement;
namespace a = pal::native_v1::config::plugin_attach;
using A = r::Action;
using R = r::Result;
using S = r::Status;
using C = r::Code;
using M = r::Member;
int main() {
    r::Owner owner;
    auto step = owner.begin({1, "p", M::generation, 42, true, false});
    auto settle = [&](r::Payload payload) {
        auto before = step;
        step = owner.settle(
            {before.ticket, before.sequence, before.action, before.target, std::move(payload)});
        assert(step.code == C::ok && step.ticket == before.ticket &&
               step.sequence == before.sequence + 1);
    };
    auto ok = a::CallbackReceipt{S::ok, {}};
    assert(step.action == A::preflight && step.detail.membership == 42);
    assert(owner.close(step.ticket) == C::unavailable);
    assert(owner.begin({2, "p", M::generation, 43, true, false}).code == C::invalid);
    assert(owner.settle({step.ticket, step.sequence + 1, step.action, "p", ok}).code == C::stale);
    settle(ok);
    assert(step.action == A::withdraw);
    settle(a::CallbackReceipt{S::error, "withdraw refused"});
    assert(step.action == A::resume);
    settle(ok);
    assert(step.action == A::publish_attached_error && step.diagnostic == "withdraw refused");
    settle(ok);
    assert(step.detail.result == R::operation && step.status == S::error);
    assert(owner.close(step.ticket) == C::ok);
    step = owner.begin({3, "p", M::generation, 42, true, false});
    settle(ok);
    settle(ok);
    assert(step.action == A::commit);
    settle(ok);
    assert(step.action == A::mark_detached);
    settle(ok);
    assert(step.action == A::cleanup);
    settle(r::Errors{{"one", "two"}});
    assert(step.action == A::retain_failure && step.detail.errors.size() == 2);
    settle(ok);
    assert(step.action == A::publish_cleanup_failed && step.diagnostic == "one; two");
    settle(ok);
    assert(step.status == S::error && owner.close(step.ticket) == C::ok);
    step = owner.begin({4, "p", M::generation, 42, true, true});
    assert(step.action == A::cleanup);
    settle(r::Errors{{"one", "two"}});
    settle(ok);
    assert(step.diagnostic == "one\ntwo");
    settle(ok);
    assert(owner.close(step.ticket) == C::ok);
    step = owner.begin({5, "p", M::generation, 42, true, true});
    settle(r::Errors{});
    assert(step.action == A::finalize);
    settle(ok);
    assert(step.status == S::ok && owner.close(step.ticket) == C::ok);
    step = owner.begin({6, "rollback", M::rollback, 43, false, false});
    settle(r::Errors{{"rollback failed"}});
    assert(step.action == A::publish_cleanup_failed);
    settle(ok);
    assert(step.status == S::error && owner.close(step.ticket) == C::ok);
    step = owner.begin({7, "vacant", M::vacant, 0, true, false});
    settle(ok);
    assert(step.status == S::ok && owner.close(step.ticket) == C::ok);
    step = owner.begin({8, "missing", M::vacant, 0, false, false});
    assert(step.status == S::not_found && owner.close(step.ticket) == C::ok);
    assert(owner.begin({9, "bad", M::generation, 44, false, false}).code == C::invalid);
    assert(owner.active() == 0);
}
