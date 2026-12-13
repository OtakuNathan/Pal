#include "../../../experiments/native_core/config/plugin_publication.hpp"
#include <cassert>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native publication fixture requires no exceptions
#endif
namespace p = pal::native_v1::config::plugin_publication;
namespace a = pal::native_v1::config::plugin_attach;
using A = p::Action;
using C = p::Code;
using S = p::Status;
using R = p::Result;
using RS = p::RecordState;
int main() {
    p::Owner owner;
    auto ok = a::CallbackReceipt{S::ok, {}};
    auto failed = a::CallbackReceipt{S::error, "primary"};
    auto step = owner.begin({1, "fixture", "module", false, false, true, true, false});
    auto settle = [&](p::Payload payload) {
        auto old = step;
        step = owner.settle({old.ticket, old.sequence, old.action, old.target, std::move(payload)});
        assert(step.code == C::ok && step.ticket == old.ticket &&
               step.sequence == old.sequence + 1);
    };
    auto run_to = [&](A target) {
        while (step.action != target) {
            assert(step.action != A::done);
            if (step.action == A::bind_generation)
                settle(p::Bound{S::ok, 17, {}});
            else
                settle(ok);
        }
    };
    assert(step.action == A::load && owner.close(step.ticket) == C::unavailable);
    assert(owner.begin({2, "fixture", "module", false, false, true, true, false}).code ==
           C::invalid);
    assert(owner.settle({step.ticket, step.sequence + 1, step.action, step.target, ok}).code ==
           C::stale);
    for (unsigned i = 1; i <= 22; ++i) {
        assert(static_cast<unsigned>(step.action) == i);
        if (step.action == A::bind_generation)
            settle(p::Bound{S::ok, 17, {}});
        else
            settle(ok);
    }
    assert(step.action == A::done && step.status == S::ok && step.detail.membership == 17);
    assert(owner.close(step.ticket) == C::ok);
    step = owner.begin({3, "fixture", "module", false, false, true, true, true});
    assert(step.action == A::publish_failure &&
           step.diagnostic == "module already registered: module");
    settle(ok);
    assert(step.status == S::error && owner.close(step.ticket) == C::ok);
    step = owner.begin({4, "fixture", "module", false, false, true, true, false});
    settle(failed);
    assert(step.action == A::rollback);
    settle(p::RollbackReceipt{{"cleanup"}, 0});
    assert(step.action == A::retain_rollback);
    settle(ok);
    assert(step.action == A::publish_failure && step.detail.record_state == RS::cleanup_failed &&
           step.diagnostic == "primary\ncleanup");
    settle(ok);
    assert(step.status == S::error && owner.close(step.ticket) == C::ok);
    for (bool errors : {false, true}) {
        step =
            owner.begin({errors ? 6u : 5u, "fixture", "module", false, false, true, true, false});
        run_to(A::observer);
        settle(failed);
        assert(step.action == A::rollback);
        assert(owner
                   .settle({step.ticket, step.sequence, step.action, step.target,
                            p::RollbackReceipt{{}, 18}})
                   .code == C::invalid);
        assert(owner.observe(step.ticket).sequence == step.sequence);
        settle(p::RollbackReceipt{
            errors ? std::vector<std::string>{"cleanup"} : std::vector<std::string>{}, 17});
        assert(step.action == (errors ? A::retain_generation : A::release_generation));
        settle(ok);
        assert(step.action == A::publish_failure &&
               step.detail.record_state == (errors ? RS::cleanup_failed : RS::load_failed));
        settle(ok);
        assert(step.status == S::error && owner.close(step.ticket) == C::ok);
    }
    step = owner.begin({7, "fixture", "module", false, false, true, true, false});
    run_to(A::bind_generation);
    assert(owner
               .settle({step.ticket, step.sequence, step.action, step.target,
                        p::Bound{S::error, 17, "uncertain"}})
               .code == C::invalid);
    settle(p::Bound{S::error, 0, "claim refused"});
    assert(step.action == A::rollback);
    settle(failed);
    assert(step.action == A::done && step.detail.result == R::propagate &&
           step.diagnostic == "primary");
    assert(owner.close(step.ticket) == C::ok && owner.active() == 0);
}
