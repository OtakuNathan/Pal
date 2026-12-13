#include "../../../experiments/native_core/config/plugin_scope_rollback.hpp"
#include <cassert>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native scope rollback fixture requires no exceptions
#endif
namespace r = pal::native_v1::config::plugin_scope_rollback;
namespace a = pal::native_v1::config::plugin_attach;
using A = r::Action;
using S = r::Status;
using R = r::Result;
using C = r::Code;
using P = r::Registration;
int main() {
    r::Owner owner;
    auto step = owner.begin({1, "fixture", true, true});
    auto ok = a::CallbackReceipt{S::ok, {}};
    auto settle = [&](r::Payload payload) {
        auto before = step;
        step = owner.settle(
            {before.ticket, before.sequence, before.action, before.target, std::move(payload)});
        assert(step.code == C::ok && step.ticket == before.ticket &&
               step.sequence == before.sequence + 1);
    };
    assert(step.action == A::prepare && owner.close(step.ticket) == C::unavailable);
    settle(ok);
    assert(step.action == A::begin_retirement);
    settle(r::PhaseReceipt{S::ok, P::Withdrawing, {}});
    assert(step.action == A::revoke);
    assert(owner.settle({step.ticket, step.sequence + 1, step.action, step.target, ok}).code ==
           C::stale);
    settle(ok);
    assert(step.action == A::unmount);
    settle(a::CallbackReceipt{S::error, "refused"});
    assert(step.action == A::done && step.detail.errors[0] == "Rollback failed:\nrefused");
    assert(owner.close(step.ticket) == C::ok);
    step = owner.begin({2, "fixture", true, true});
    settle(ok);
    settle(r::PhaseReceipt{S::ok, P::Withdrawing, {}});
    for (auto action :
         {A::revoke, A::unmount, A::withdraw_surface, A::unregister, A::mark_withdrawn}) {
        assert(step.action == action);
        settle(ok);
    }
    assert(step.action == A::close_stack);
    settle(r::Errors{{"retained callback"}});
    assert(step.action == A::done && step.detail.errors[0] == "retained callback");
    assert(owner.close(step.ticket) == C::ok);
    step = owner.begin({3, "fixture", true, true});
    settle(ok);
    settle(r::PhaseReceipt{S::ok, P::Cleaning, {}});
    assert(step.action == A::close_stack);
    settle(r::Errors{});
    assert(step.action == A::drop_import);
    settle(ok);
    assert(step.action == A::inspect_registration);
    settle(r::PhaseReceipt{S::ok, P::Cleaning, {}});
    assert(step.action == A::close_registration);
    settle(ok);
    assert(step.action == A::done && step.status == S::ok && owner.close(step.ticket) == C::ok);
    step = owner.begin({4, "absent", false, false});
    assert(step.action == A::drop_import);
    settle(a::CallbackReceipt{S::error, "fixture"});
    assert(step.detail.errors[0] == "Import cleanup failed:\nfixture" &&
           owner.close(step.ticket) == C::ok);
    step = owner.begin({5, "fixture", true, false});
    settle(r::PhaseReceipt{S::ok, P::Withdrawing, {}});
    assert(step.detail.result == R::propagate && owner.close(step.ticket) == C::ok);
    assert(owner.active() == 0);
}
