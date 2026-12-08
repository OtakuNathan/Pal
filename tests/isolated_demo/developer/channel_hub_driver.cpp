#include "hub_lifecycle.hpp"
#include <cassert>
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
}
