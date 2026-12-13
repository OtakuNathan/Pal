#include "../../../experiments/native_core/config/plugin_batch.hpp"
#include <cassert>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native plugin batch test requires no exceptions
#endif
namespace b = pal::native_v1::config::plugin_batch;
namespace a = pal::native_v1::config::plugin_attach;
namespace g = pal::native_v1::config::plugin_dependency;
using C = b::Code;
using A = b::Action;
using M = b::Mode;
using S = b::Status;
int main() {
    b::Owner owner;
    auto nodes = std::vector<g::Node>{
        {"root", {}, {}, true}, {"child", {"root"}, {}, true}, {"grand", {"child"}, {}, true}};
    auto step = owner.begin({1, M::startup, {}, true, nodes});
    auto settle = [&](b::Payload payload) {
        auto before = step;
        step = owner.settle(
            {before.ticket, before.sequence, before.action, before.target, std::move(payload)});
        assert(step.code == C::ok && step.ticket == before.ticket &&
               step.sequence == before.sequence + 1);
    };
    assert(step.action == A::probe_enabled && step.target == "root");
    assert(owner.lookup(1).ticket == step.ticket);
    assert(owner.settle({step.ticket, step.sequence + 1, step.action, step.target, b::Fact{true}})
               .code == C::stale);
    assert(owner.settle({step.ticket, step.sequence, step.action, "child", b::Fact{true}}).code ==
           C::stale);
    assert(
        owner.settle({step.ticket, step.sequence, step.action, step.target, b::Completed{}}).code ==
        C::invalid);
    settle(b::Fact{true});
    assert(step.action == A::attach && step.target == "root");
    settle(a::CallbackReceipt{S::error, "fixture"});
    assert(step.action == A::probe_enabled && step.target == "child");
    settle(b::Fact{false});
    assert(step.action == A::probe_enabled && step.target == "grand");
    settle(b::Fact{true});
    settle(a::CallbackReceipt{S::ok, {}});
    assert(step.action == A::done && step.status == S::ok);
    assert(owner.close(step.ticket) == C::ok);
    auto stale = step.ticket;
    step = owner.begin({2, M::detach, "root", true, nodes});
    assert(step.ticket != stale && step.action == A::suspend && step.target == "grand");
    settle(b::Completed{});
    assert(step.action == A::detach && step.target == "grand");
    settle(a::CallbackReceipt{S::ok, {}});
    assert(step.action == A::suspend && step.target == "child");
    settle(b::Completed{});
    settle(a::CallbackReceipt{S::error, "cleanup debt"});
    assert(step.action == A::done && step.status == S::error && step.blocked_by == "child" &&
           step.diagnostic == "cleanup debt");
    assert(owner.observe(step.ticket).diagnostic == "cleanup debt");
    assert(owner.close(step.ticket) == C::ok && owner.observe(stale).code == C::stale);
    step = owner.begin({3, M::detach, "root", true, {{"root", {}, {}, true}}});
    assert(step.action == A::detach && step.target == "root");
    settle(a::CallbackReceipt{S::error, "root refused"});
    assert(step.status == S::error && step.blocked_by.empty());
    assert(owner.close(step.ticket) == C::ok);
    step = owner.begin({4, M::shutdown, {}, true, nodes});
    assert(step.action == A::detach && step.target == "grand");
    settle(a::CallbackReceipt{S::ok, {}});
    assert(step.action == A::detach && step.target == "child");
    settle(a::CallbackReceipt{S::ok, {}});
    assert(step.action == A::detach && step.target == "root");
    settle(a::CallbackReceipt{S::ok, {}});
    assert(step.action == A::verify_empty);
    settle(b::Fact{false});
    assert(step.action == A::done && step.status == S::error);
    assert(owner.close(step.ticket) == C::ok);
    step = owner.begin({5, M::shutdown, {}, true, {}});
    assert(step.action == A::verify_empty);
    settle(b::Fact{true});
    assert(step.action == A::done && step.status == S::ok);
    assert(owner.close(step.ticket) == C::ok);
    auto cycle = std::vector<g::Node>{{"b", {"a"}, {}, true}, {"a", {"b"}, {}, true}};
    step = owner.begin({6, M::startup, {}, true, cycle});
    assert(step.action == A::probe_enabled && step.target == "a");
    settle(b::Fact{false});
    assert(step.action == A::probe_enabled && step.target == "b");
    assert(owner.close(step.ticket) == C::ok);
    assert(owner.begin({7, M::shutdown, {}, true, cycle}).code == C::cycle);
    auto missing = owner.begin({8, M::detach, "missing", false, nodes});
    assert(!missing.ticket && missing.status == S::not_found);
    assert(owner.begin({9, M::detach, "", false, nodes}).status == S::not_found);
    assert(owner.active() == 0);
}
