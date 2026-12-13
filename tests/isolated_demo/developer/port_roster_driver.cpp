#include "port_roster.hpp"
#include <cassert>
#include <thread>

#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Port roster driver requires exception-disabled compilation
#endif

int main() {
    using namespace pal::native_v1::kernel;
    using S = PortNameRelation::State;
    using E = PortNameRelation::Event;
    for (auto relation : {S::Vacant, S::Self, S::Other})
        assert(port_name_target(relation, E::Publish) == S::Self);
    assert(port_name_target(S::Vacant, E::Withdraw) == S::Vacant);
    assert(port_name_target(S::Self, E::Withdraw) == S::Vacant);
    assert(port_name_target(S::Other, E::Withdraw) == S::Other);

    ResidentPortRoster owner;
    auto declaration = owner.declare({"module:first", 1});
    assert(declaration.code == PortCode::ok && declaration.contract == 1 && !declaration.payload);
    assert(owner.declare({"module:first", 2}).code == PortCode::conflict);
    auto first = owner.publish({{{"module:first", 3}, {"module:second", 4}}});
    assert(first.code == PortCode::ok && first.changes.size() == 2);
    auto before = owner.read().rows;
    assert(before.size() == 2 && before[0].token == 3 && before[1].token == 4);
    assert(owner.publish({{{"module:first", 5}, {"module:third", 0}}}).code == PortCode::invalid);
    assert(owner.publish({{{"module:first", 4}}}).code == PortCode::conflict);
    assert(owner.publish({{{"module:first", 5}, {"module:first", 6}}}).code == PortCode::invalid);
    assert(owner.read().rows == before);

    auto replacement = owner.publish({{{"module:first", 7}, {"module:third", 8}}});
    assert(replacement.code == PortCode::ok && replacement.changes[0].previous == 3 &&
           replacement.changes[0].current == 7);
    auto view = owner.read();
    assert(view.rows.size() == 3 && view.rows[0].token == 7 && view.rows[2].token == 8);
    assert(owner.withdraw({{{"module:first", 3}, {"module:second", 4}}}).changes.size() == 1);
    assert(owner.lookup("module:first").payload == 7);
    assert(owner.lookup("module:second").payload == 0);
    assert(owner.withdraw({{{"module:first", 7}, {"module:first", 0}}}).code == PortCode::invalid);
    assert(owner.lookup("module:first").payload == 7);
    bool refused = false;
    std::thread foreign(
        [&] { refused = owner.withdraw({{{"module:first", 7}}}).code == PortCode::foreign_owner; });
    foreign.join();
    assert(refused && owner.lookup("module:first").payload == 7);
    assert(owner.withdraw({{{"module:first", 7}, {"module:third", 8}}}).changes.size() == 2);
    assert(owner.read().rows.empty() && owner.lookup("module:first").contract == 1);
}
