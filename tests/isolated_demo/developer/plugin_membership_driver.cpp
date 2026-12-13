#include "../../../experiments/native_core/config/plugin_membership.hpp"
#include <cassert>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native plugin membership fixture requires no exceptions
#endif
namespace m = pal::native_v1::config::plugin_membership;
using K = m::Kind;
using C = m::Code;
int main() {
    m::Owner owner;
    assert(owner.lookup("a").kind == K::Vacant && owner.read().rows.empty());
    assert(owner.claim({"", K::Generation, 1}).code == C::invalid);
    auto a = owner.claim({"a", K::Generation, 1});
    assert(a.code == C::ok && a.ticket == 1 && a.generation == 1 && a.payload == 1);
    auto occupied = owner.claim({"a", K::Rollback, 2});
    assert(occupied.code == C::occupied && occupied.ticket == a.ticket);
    assert(owner.claim({"b", K::Rollback, 1}).code == C::invalid);
    auto b = owner.claim({"b", K::Rollback, 2});
    assert(b.code == C::ok && b.ticket == 2 && b.generation == 0);
    auto c = owner.claim({"c", K::Generation, 3});
    assert(c.code == C::ok && c.ticket == 3 && c.generation == 2);
    assert(owner.release({"a", K::Rollback, a.ticket, true}).code == C::stale);
    assert(owner.release({"a", K::Generation, c.ticket, true}).code == C::stale);
    assert(owner.release({"a", K::Generation, a.ticket, false}).code == C::cleanup_pending);
    assert(owner.lookup("a").ticket == a.ticket);
    auto released = owner.release({"a", K::Generation, a.ticket, true});
    assert(released.code == C::ok && released.ticket == a.ticket && released.payload == a.payload);
    auto replacement = owner.claim({"a", K::Generation, 4});
    assert(replacement.code == C::ok && replacement.generation == 3 &&
           replacement.ticket > a.ticket);
    assert(owner.release({"a", K::Generation, a.ticket, true}).code == C::stale &&
           owner.lookup("a").ticket == replacement.ticket);
    auto roster = owner.read();
    assert(roster.rows.size() == 3 && roster.rows[0].id == "b" && roster.rows[1].id == "c" &&
           roster.rows[2].id == "a");
    assert(owner.release({"b", K::Rollback, b.ticket, false}).code == C::cleanup_pending);
    assert(owner.release({"b", K::Rollback, b.ticket, true}).code == C::ok);
    assert(owner.release({"c", K::Generation, c.ticket, true}).code == C::ok);
    assert(owner.release({"a", K::Generation, replacement.ticket, true}).code == C::ok);
    assert(owner.read().rows.empty());
}
