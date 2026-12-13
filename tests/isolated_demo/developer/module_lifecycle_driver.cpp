#include "module_lifecycle.hpp"
#include <cassert>
#include <thread>

#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Module lifecycle driver requires exception-disabled compilation
#endif

int main() {
    using namespace pal::native_v1::kernel::lifecycle;
    ResidentDirectory directory;
    assert(directory.register_owner({"first", 11}) == Code::ok);
    assert(directory.register_owner({"second", 12}) == Code::ok);
    assert(directory.bind({"module", "second"}) == Code::ok);
    auto route = directory.resolve("module");
    assert(route.direct && route.candidates.size() == 1 && route.candidates[0].token == 12);

    assert(directory.begin({Action::detach, "different", "module"}).code == Code::invalid);
    auto unicode = directory.begin({Action::detach, " module\xe3\x80\x80", "module"});
    assert(unicode.code == Code::ok && unicode.direct &&
           directory.abandon({unicode.ticket}) == Code::ok);
    auto detach = directory.begin({Action::detach, "module", "module"});
    assert(detach.code == Code::ok && detach.ticket && detach.direct);
    assert(directory.begin({Action::detach, "module", "module"}).code == Code::busy);
    assert(directory.select({detach.ticket, {{12, true}}}).code == Code::invalid);
    auto call = directory.select({detach.ticket, {}});
    assert(call.code == Code::ok && call.ticket == detach.ticket && call.owner == 12);
    assert(directory.register_owner({"second", 13}) == Code::ok);
    auto retained = directory.read().retained;
    assert(std::ranges::find(retained, 12) != retained.end());
    assert(directory.settle({call.ticket + 1, 12, "module", "second", "ok"}) == Code::stale);
    assert(directory.settle({call.ticket, 13, "module", "second", "ok"}) == Code::invalid);
    assert(directory.settle({call.ticket, 12, "other", "second", "ok"}) == Code::invalid);
    assert(directory.read().detached.empty());
    assert(directory.settle({call.ticket, 12, "module", "second", "ok"}) == Code::ok);
    assert(directory.read().detached == std::vector<std::string>{"module"});
    retained = directory.read().retained;
    assert(std::ranges::find(retained, 12) == retained.end());

    auto reattach = directory.begin({Action::reattach, "module", "module"});
    auto next = directory.select({reattach.ticket, {}});
    assert(next.owner == 13);
    assert(directory.settle({next.ticket, 13, "module", "second", "error"}) == Code::ok);
    assert(directory.read().detached.size() == 1);
    reattach = directory.begin({Action::reattach, "module", "module"});
    next = directory.select({reattach.ticket, {}});
    assert(directory.settle({next.ticket, 13, "module", "second", "ok"}) == Code::ok);
    assert(directory.read().detached.empty());

    auto fallback = directory.begin({Action::detach, "unknown", "unknown"});
    assert(!fallback.direct && fallback.candidates.size() == 2);
    assert(directory.select({fallback.ticket, {{13, true}}}).code == Code::invalid);
    assert(directory.select({fallback.ticket, {{11, false}}}).code == Code::invalid);
    assert(directory.select({fallback.ticket, {{11, true}, {13, false}}}).code == Code::invalid);
    auto none = directory.select({fallback.ticket, {{11, false}, {13, false}}});
    assert(none.code == Code::ok && !none.ticket && !none.owner);
    assert(directory.abandon({fallback.ticket}) == Code::stale);
    fallback = directory.begin({Action::detach, "unknown", "unknown"});
    auto selected = directory.select({fallback.ticket, {{11, false}, {13, true}}});
    assert(selected.owner == 13 && directory.abandon({selected.ticket}) == Code::ok);
    assert(directory.read().detached.empty());
    bool refused = false;
    std::thread foreign([&] {
        refused = directory.begin({Action::detach, "module", "module"}).code == Code::foreign_owner;
    });
    foreign.join();
    assert(refused);
}
