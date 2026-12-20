#include "module_roster.hpp"
#include "../history/l3_directory.hpp"
#include <cassert>
#include <thread>

#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Module roster driver requires exception-disabled compilation
#endif

int main() {
    using namespace pal::native_v1::kernel;
    using S = ModuleNameRelation::State;
    using E = ModuleNameRelation::Event;
    assert(module_name_target(S::Vacant, E::Claim) == S::Self);
    assert(!module_name_target(S::Self, E::Claim));
    assert(!module_name_target(S::Other, E::Claim));
    assert(module_name_target(S::Vacant, E::Release) == S::Vacant);
    assert(module_name_target(S::Self, E::Release) == S::Vacant);
    assert(module_name_target(S::Other, E::Release) == S::Other);

    ResidentModuleRoster owner;
    assert(owner.read().rows.empty());
    assert(owner.claim({"", 1}).code == ModuleCode::invalid);
    auto first = owner.claim({"first", 1});
    auto second = owner.claim({"second", 2});
    assert(first.code == ModuleCode::ok && first.ticket && first.payload == 1);
    assert(second.code == ModuleCode::ok && second.ticket > first.ticket);
    assert(owner.claim({"first", 3}).code == ModuleCode::duplicate);
    assert(owner.claim({"third", 2}).code == ModuleCode::invalid);
    assert(owner.release({"first", second.ticket}).ticket == 0);
    assert(owner.lookup("first").ticket == first.ticket);
    assert(owner.release({"first", first.ticket}).payload == 1);
    auto replacement = owner.claim({"first", 4});
    assert(replacement.ticket > second.ticket && replacement.payload == 4);
    assert(owner.release({"first", first.ticket}).ticket == 0);
    auto view = owner.read();
    assert(view.rows.size() == 2 && view.rows.front().id == "second" &&
           view.rows.back().id == "first");
    assert(view.rows.back().ticket == replacement.ticket);
    bool foreign = false;
    std::thread worker([&] {
        foreign = owner.release({"first", replacement.ticket}).code == ModuleCode::foreign_owner;
    });
    worker.join();
    assert(foreign && owner.lookup("first").ticket == replacement.ticket);
    assert(owner.release({"second", second.ticket}).payload == 2);
    assert(owner.release({"first", replacement.ticket}).payload == 4);
    assert(owner.release({"first", replacement.ticket}).ticket == 0);
    assert(owner.read().rows.empty());

    using W = ModuleWorkAction;
    auto work = owner.claim({"work", 5});
    assert(work.code == ModuleCode::ok);
    auto one = owner.background({work.ticket, W::acquire});
    auto two = owner.background({work.ticket, W::acquire});
    assert(one.token && two.token > one.token && two.active == 2 && !two.retired);
    assert(owner.background({work.ticket, W::retire}).code == ModuleCode::busy);
    assert(owner.release({"work", work.ticket}).code == ModuleCode::busy);
    assert(owner.background({work.ticket, W::close, two.token + 1}).active == 2);
    assert(owner.background({work.ticket, W::close, one.token}).active == 1);
    assert(owner.background({work.ticket, W::close, one.token}).active == 1);
    assert(owner.background({work.ticket, W::close, two.token}).active == 0);
    assert(owner.background({work.ticket, W::retire}).retired);
    auto refused_acquire = owner.background({work.ticket, W::acquire});
    assert(refused_acquire.code == ModuleCode::ok && !refused_acquire.token &&
           refused_acquire.retired);
    assert(!owner.background({work.ticket, W::resume}).retired);
    assert(owner.release({"work", work.ticket}).code == ModuleCode::ok);
    auto newer = owner.claim({"work", 6});
    auto active = owner.background({newer.ticket, W::acquire});
    assert(active.token > two.token && active.active == 1);
    assert(owner.background({work.ticket, W::close, active.token}).retired);
    assert(owner.background({work.ticket, W::resume}).retired);
    assert(!owner.background({work.ticket, W::acquire}).token);
    assert(owner.background({newer.ticket, W::inspect}).active == 1);
    std::thread foreign_work([&] {
        foreign = owner.background({newer.ticket, W::close, active.token}).code ==
                  ModuleCode::foreign_owner;
    });
    foreign_work.join();
    assert(foreign && owner.background({newer.ticket, W::inspect}).active == 1);
    assert(owner.background({newer.ticket, W::close, active.token}).active == 0);
    assert(owner.release({"work", newer.ticket}).code == ModuleCode::ok);

    // L3 uses the identical generated ownership mechanism with a separately
    // owned selection value; deletion of a mount is not a selection fallback.
    pal::native_v1::memory::ResidentL3Directory providers;
    assert(providers.selection().id == "null_l3");
    assert(providers.validate("bad id").code == ModuleCode::invalid);
    assert(providers.claim({".bad", 1}).code == ModuleCode::invalid);
    auto l3 = providers.claim({"one-v1", 1});
    assert(l3.code == ModuleCode::ok && providers.validate("one-v1").code == ModuleCode::duplicate);
    assert(providers.adopt({"one-v1", true}).id == "one-v1");
    assert(providers.adopt({"replacement", true}).id == "one-v1");
    assert(providers.release({"one-v1", l3.ticket}).payload == 1);
    assert(providers.selection().id == "one-v1" && !providers.lookup("one-v1").payload);
    auto l3_new = providers.claim({"one-v1", 2});
    assert(l3_new.ticket > l3.ticket);
    assert(!providers.release({"one-v1", l3.ticket}).payload);
    assert(providers.lookup("one-v1").payload == 2);
    assert(providers.adopt({"replacement", false}).id == "replacement");
    std::thread foreign_selection(
        [&] { foreign = providers.adopt({"foreign", false}).code == ModuleCode::foreign_owner; });
    foreign_selection.join();
    assert(foreign && providers.selection().id == "replacement");
    assert(providers.adopt({"null_l3", false}).id == "null_l3");
    assert(providers.adopt({"null_l3", true}).id == "null_l3");
    assert(providers.adopt({"replacement", true}).id == "replacement");

    using namespace pal::native_v1::memory;
    ResidentL3CatalogIdentity catalog;
    assert(catalog.observe({"first", false}).code == CatalogCode::ok);
    assert(catalog.observe({"other", false}).code == CatalogCode::ok); // validation is not a claim
    assert(catalog.observe({"first", true}).code == CatalogCode::ok);
    assert(catalog.observe({"first", true}).code == CatalogCode::ok);
    assert(catalog.observe({"other", false}).code == CatalogCode::conflict);
    assert(catalog.observe({"other", true}).code == CatalogCode::conflict);
    assert(catalog.observe({"", true}).code == CatalogCode::invalid);
    std::thread foreign_catalog(
        [&] { foreign = catalog.observe({"first", false}).code == CatalogCode::foreign_owner; });
    foreign_catalog.join();
    assert(foreign);
    assert(catalog.observe({"first", false}).code == CatalogCode::ok);
    assert(providers.committed({"replacement", "one", "replacement", "one"}).ready);
    assert(!providers.committed({"replacement", "one", "replacement", "two"}).ready);
    assert(!providers.committed({"replacement", "one", "other", "one"}).ready);
    for (bool repository_current : {false, true})
        for (bool backend_ready : {false, true})
            for (bool selected : {false, true}) {
                auto bound = providers.bound({selected ? "replacement" : "other", "one",
                                              repository_current ? "one" : "two", backend_ready});
                assert(bound.code == ModuleCode::ok &&
                       bound.ready == (repository_current && backend_ready && selected));
            }

    ResidentL3Directory bind_owner;
    auto mounted = bind_owner.claim({"candidate", 1});
    assert(mounted.code == ModuleCode::ok);
    assert(
        bind_owner.begin_binding({{"candidate", "g1", "other", "g1"}, mounted.ticket, 1, "catalog"})
            .code == BindingCode::invalid);
    assert(bind_owner
               .begin_binding(
                   {{"candidate", "g1", "candidate", "g1"}, mounted.ticket + 1, 1, "catalog"})
               .code == BindingCode::stale);
    auto request =
        BindingBegin{{"candidate", "g1", "candidate", "g1"}, mounted.ticket, 1, "catalog"};
    auto pin = bind_owner.begin_binding(request);
    assert(pin.code == BindingCode::ok && pin.operation && pin.mount == mounted.ticket);
    assert(bind_owner.release({"candidate", mounted.ticket}).code == ModuleCode::busy);
    assert(bind_owner.claim({"replacement", 2}).code == ModuleCode::busy);
    assert(bind_owner.adopt({"other", false}).code == ModuleCode::busy);
    assert(bind_owner.begin_binding(request).code == BindingCode::busy);
    auto foreign_pin = pin;
    ++foreign_pin.operation;
    assert(bind_owner.settle_binding({foreign_pin, true, "candidate", "g1", "g1", "catalog", true})
               .code == BindingCode::stale);
    foreign_pin = pin;
    ++foreign_pin.mount;
    assert(bind_owner.settle_binding({foreign_pin, true, "candidate", "g1", "g1", "catalog", true})
               .code == BindingCode::stale);
    assert(bind_owner.binding().operation == pin.operation &&
           bind_owner.selection().id == "null_l3");
    std::thread foreign_binding([&] {
        foreign =
            bind_owner.settle_binding({pin, true, "candidate", "g1", "g1", "catalog", true}).code ==
            BindingCode::foreign_owner;
    });
    foreign_binding.join();
    assert(foreign && bind_owner.binding().operation == pin.operation);
    assert(bind_owner.settle_binding({pin, false, "", "", "", "", false}).code == BindingCode::ok);
    assert(!bind_owner.binding().operation && bind_owner.selection().id == "null_l3");
    auto second_pin = bind_owner.begin_binding(request);
    assert(second_pin.operation > pin.operation);
    assert(bind_owner.settle_binding({pin, true, "candidate", "g1", "g1", "catalog", true}).code ==
           BindingCode::stale);
    assert(bind_owner.settle_binding({second_pin, true, "candidate", "g1", "g1", "different", true})
               .code == BindingCode::catalog_changed);
    assert(!bind_owner.binding().operation && bind_owner.selection().id == "null_l3");
    auto third_pin = bind_owner.begin_binding(request);
    assert(bind_owner.settle_binding({third_pin, true, "candidate", "g1", "g2", "catalog", true})
               .code == BindingCode::effect_mismatch);
    assert(!bind_owner.binding().operation && bind_owner.selection().id == "null_l3");
    auto unready_pin = bind_owner.begin_binding(request);
    assert(bind_owner.settle_binding({unready_pin, true, "candidate", "g1", "g1", "catalog", false})
               .code == BindingCode::backend_unready);
    assert(!bind_owner.binding().operation && bind_owner.selection().id == "null_l3");
    auto final_pin = bind_owner.begin_binding(request);
    assert(bind_owner.settle_binding({final_pin, true, "candidate", "g1", "g1", "catalog", true})
               .code == BindingCode::ok);
    assert(bind_owner.selection().id == "candidate" && !bind_owner.binding().operation);
    assert(bind_owner.release({"candidate", mounted.ticket}).code == ModuleCode::ok);
    auto remounted = bind_owner.claim({"candidate", 2});
    assert(remounted.ticket > mounted.ticket &&
           bind_owner.begin_binding(request).code == BindingCode::stale);
}
