#include "../../../experiments/native_core/config/plugin_attach.hpp"
#include <cassert>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native plugin attach fixture requires no exceptions
#endif
namespace c = pal::native_v1::config::plugin_attach;
using C = c::Code;
using A = c::Action;
using S = c::Status;
using U = c::Update;
int main() {
    c::Owner owner;
    auto step = owner.begin({1, "root", false, false, true, {"dep1", "dep2"}});
    auto ticket = step.ticket;
    auto settle = [&](c::Payload payload) {
        auto before = step.sequence;
        step = owner.settle({ticket, before, step.action, step.target, std::move(payload)});
        assert(step.code == C::ok && step.ticket == ticket && step.sequence == before + 1);
    };
    assert(step.action == A::probe_dependency && step.target == "dep1");
    assert(owner.lookup(1).ticket == ticket);
    assert(owner
               .settle({ticket, step.sequence + 1, step.action, step.target,
                        c::DependencyFacts{true, true, true, false}})
               .code == C::stale);
    assert(owner
               .settle({ticket, step.sequence, step.action, "wrong",
                        c::DependencyFacts{true, true, true, false}})
               .code == C::stale);
    assert(owner.settle({ticket, step.sequence, step.action, step.target, c::Cleared{true}}).code ==
           C::invalid);
    assert(owner.observe(ticket).sequence == step.sequence);
    auto cycle = owner.begin({2, "root", false, false, true, {}});
    assert(cycle.action == A::done && !cycle.ticket && cycle.update == U::load_failed &&
           cycle.diagnostic == "plugin dependency cycle at root");
    auto nested = owner.begin({3, "dep1", false, false, true, {}});
    assert(nested.action == A::blockers && owner.active() == 2);
    assert(owner.close(nested.ticket) == C::ok);
    settle(c::DependencyFacts{true, true, false, false});
    assert(step.action == A::attach_dependency && step.target == "dep1");
    settle(c::CallbackReceipt{S::ok, {}});
    assert(step.action == A::probe_dependency && step.target == "dep2");
    settle(c::DependencyFacts{true, true, true, false});
    assert(step.action == A::blockers);
    settle(c::Names{});
    assert(step.action == A::attach_self);
    settle(c::CallbackReceipt{S::ok, {}});
    assert(step.action == A::list_restore);
    settle(c::Names{{"child", "skipped", "last"}});
    assert(step.action == A::probe_restore && step.target == "child");
    settle(c::RestoreFacts{true, true});
    assert(step.action == A::clear_suspension);
    settle(c::Cleared{true});
    assert(step.action == A::attach_restore);
    settle(c::CallbackReceipt{S::error, "fixture"});
    assert(step.action == A::probe_restore && step.target == "skipped");
    settle(c::RestoreFacts{true, false});
    assert(step.action == A::probe_restore && step.target == "last");
    settle(c::RestoreFacts{true, true});
    settle(c::Cleared{false});
    assert(step.action == A::done && step.status == S::error && step.update == U::attached);
    assert(step.diagnostic == "Dependent restoration failed:\nchild: fixture");
    assert(owner.observe(ticket).diagnostic == step.diagnostic);
    assert(owner.settle({ticket, step.sequence, A::done, "", c::Names{}}).code == C::stale);
    assert(owner.close(ticket) == C::ok && owner.close(ticket) == C::stale && owner.active() == 0);
    assert(owner.lookup(1).code == C::stale);
    auto missing = owner.begin({4, "missing", false, false, false, {}});
    assert(missing.status == S::not_found && !missing.ticket);
    auto removal = owner.begin({5, "removed", false, true, true, {}});
    assert(removal.update == U::load_failed && removal.status == S::error && !removal.ticket);
    step = owner.begin({6, "root", false, false, true, {"missing"}});
    assert(step.ticket != ticket);
    ticket = step.ticket;
    settle(c::DependencyFacts{false, false, false, false});
    assert(step.status == S::error && step.diagnostic == "dependency disabled or missing: missing");
    assert(owner.close(ticket) == C::ok);
    step = owner.begin({7, "root", false, false, true, {}});
    ticket = step.ticket;
    settle(c::Names{{"a", "b"}});
    assert(step.status == S::error && step.diagnostic == "blocked by: a, b");
    assert(owner.close(ticket) == C::ok && !owner.active());
}
