#include "hub_directory.hpp"
#include <cassert>
#include <thread>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Channel lifecycle must compile without exceptions
#endif

int main() {
    using namespace pal::native_v1::channel;
    using E = HubAction;
    using S = HubState;
    HubOwner owner;
    auto absent = owner.read();
    assert(absent.code == HubCode::ok && absent.value == HubSnapshot{} && !absent.ticket);
    auto first = owner.prepare({E::Discover, true});
    assert(first.code == HubCode::ok && first.ticket && first.value.state == S::Discovered);
    assert(owner.prepare({E::Discover, true}).code == HubCode::busy);
    assert(owner.commit({first.ticket + 1, true}).code == HubCode::stale);
    assert(owner.abort({first.ticket, true}).value == absent.value);
    assert(owner.abort({first.ticket, true}).code == HubCode::stale);
    auto apply = [&](E event, bool empty = true) {
        auto value = owner.prepare({event, empty});
        assert(value.code == HubCode::ok && value.ticket);
        auto accepted = owner.commit({value.ticket, empty});
        assert(accepted.code == HubCode::ok && !accepted.ticket && accepted.value == value.value);
        return accepted.value;
    };
    assert(apply(E::Discover).state == S::Discovered);
    assert(apply(E::BeginTransition).state == S::Transitioning);
    assert(apply(E::RegisterTransport).transport);
    assert(apply(E::BeginDrain, false).state == S::Draining);
    assert(owner.prepare({E::DrainComplete, false}).code == HubCode::illegal_transition);
    assert(apply(E::RequestPublish, false).intent);
    assert(apply(E::DrainComplete).published);
    auto pending = owner.prepare({E::Withdraw, true});
    assert(pending.code == HubCode::ok && !pending.value.published);
    auto restored = owner.abort({pending.ticket, true});
    assert(restored.code == HubCode::ok && restored.value.published && restored.value.intent);
    assert(!apply(E::Withdraw).published);
    assert(apply(E::TransportRemoved).state == S::Detached);
    assert(apply(E::BeginRemove).state == S::Removing);
    assert(owner.prepare({E::RemoveComplete, false}).code == HubCode::illegal_transition);
    assert(apply(E::RemoveComplete) == absent.value);
    HubDirectory directory;
    auto origin = directory.ensure({"origin", "provider-a", "z-kind", "binding-a"});
    assert(origin.code == HubCode::ok && origin.created && origin.row &&
           origin.row->lifecycle.value.state == S::Discovered);
    auto pin = origin.row->pin;
    assert(directory.observe(pin.endpoint, pin.mount).value == origin.row->lifecycle.value);
    assert(directory.observe(pin.endpoint, pin.mount + 1).code == HubCode::stale);
    auto recovery = directory.ensure({"recovery", "provider-r", "a-kind", "binding-r"});
    assert(recovery.code == HubCode::ok && recovery.created && recovery.row);
    auto recovery_pin = recovery.row->pin;
    assert(directory.recovery(recovery_pin).code == HubCode::ok);
    assert(directory.prepare({recovery_pin, {E::BeginRemove, true}}).code ==
           HubCode::illegal_transition);
    auto rows = directory.list(false);
    assert(rows.code == HubCode::ok && rows.rows.size() == 2 &&
           rows.rows.front().pin == recovery_pin && rows.recovery == recovery_pin);
    auto refreshed = directory.ensure({"origin", "", "b-kind", ""});
    assert(refreshed.code == HubCode::ok && !refreshed.created && refreshed.row->pin == pin &&
           refreshed.row->identity.provider == "provider-a" &&
           refreshed.row->identity.kind == "b-kind" &&
           refreshed.row->identity.binding == "binding-a");
    auto candidate = directory.prepare({pin, {E::BeginTransition, true}});
    assert(candidate.code == HubCode::ok && candidate.row->lifecycle.ticket &&
           candidate.row->lifecycle.epoch == 0);
    assert(
        directory.commit({{pin.endpoint, pin.mount + 1}, {candidate.row->lifecycle.ticket, true}})
            .code == HubCode::stale);
    assert(directory.abort({pin, {candidate.row->lifecycle.ticket, true}}).row->lifecycle.epoch ==
           0);
    auto drive = [&](E event, bool empty = true) {
        auto prepared = directory.prepare({pin, {event, empty}});
        assert(prepared.code == HubCode::ok && prepared.row && prepared.row->lifecycle.ticket);
        auto receipt = directory.commit({pin, {prepared.row->lifecycle.ticket, empty}});
        assert(receipt.code == HubCode::ok && receipt.row && !receipt.row->lifecycle.ticket);
        return std::move(*receipt.row);
    };
    assert(drive(E::BeginTransition).lifecycle.epoch == 1);
    assert(drive(E::BeginTransition).lifecycle.epoch == 1);
    assert(drive(E::RegisterTransport).lifecycle.value.transport);
    assert(drive(E::BeginDrain).lifecycle.value.state == S::Draining);
    assert(drive(E::DrainComplete).lifecycle.value.state == S::Attached);
    assert(drive(E::RequestPublish).lifecycle.value.published);
    assert(directory.list(true).rows.size() == 1 && directory.list(true).rows.front().pin == pin);
    auto failed = directory.diagnostic({pin, "fixture diagnostic"});
    assert(failed.code == HubCode::ok && failed.row->diagnostic == "fixture diagnostic");
    auto denied = HubCode::ok;
    std::thread foreign([&] { denied = directory.update({pin, "forbidden", "", ""}).code; });
    foreign.join();
    assert(denied == HubCode::foreign_owner &&
           directory.read(pin).row->identity.provider == "provider-a");
    assert(directory.erase(pin).code == HubCode::illegal_transition);
    assert(!drive(E::Withdraw).lifecycle.value.published);
    assert(drive(E::TransportRemoved).lifecycle.value.state == S::Detached);
    assert(drive(E::BeginRemove).lifecycle.value.state == S::Removing);
    assert(drive(E::RemoveComplete).lifecycle.value == HubSnapshot{});
    assert(directory.erase(pin).code == HubCode::ok && !directory.lookup("origin").row);
    auto again = directory.ensure({"origin", "provider-b", "", ""});
    assert(again.code == HubCode::ok && again.created && again.row->pin != pin &&
           again.row->lifecycle.epoch == 0 && again.row->diagnostic.empty());
    assert(directory.read(pin).code == HubCode::stale &&
           directory.update({pin, "wrong", "", ""}).code == HubCode::stale &&
           directory.diagnostic({pin, "wrong"}).code == HubCode::stale &&
           directory.erase(pin).code == HubCode::stale);
    assert(directory.read(again.row->pin).row->identity.provider == "provider-b");
    assert(directory.observe(pin.endpoint, pin.mount).code == HubCode::stale);
    assert(directory.observe(again.row->pin.endpoint, again.row->pin.mount).value.state ==
           S::Discovered);
    std::thread foreign_observation([&] {
        assert(directory.observe(again.row->pin.endpoint, again.row->pin.mount).code ==
               HubCode::foreign_owner);
    });
    foreign_observation.join();
}
