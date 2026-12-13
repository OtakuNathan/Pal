from __future__ import annotations

import asyncio
from datetime import datetime, timedelta, timezone

from pal.control.contracts import ControlDelivery, ControlRoute
from pal.core.contracts import PendingControlRequest
from tests.legacy_host.native_bridge import NativeResidentBridge
from tests.legacy_host.native_control_requests import NativeControlRequests
from tests.test_native_live_bridge import AsyncOwner, native_module  # noqa: F401


def test_native_pending_control_exact_identity_and_phase(native_module):
    owner = native_module.PendingControlOwner(1)
    key = ("scope", "model_switch")
    result = owner.publish((*key, "first", 100, True, 2))
    code, first, retired, stage, confirmed = result
    assert (code, retired, stage, confirmed) == (0, 0, 2, False)
    def advance(token, identity, event, clock=1):
        return owner.transition((*key, identity, token, event, clock))
    assert advance(first, "wrong", 0)[0] == 2
    assert advance(first, "first", 1)[0] == 3
    assert advance(first, "first", 5, 99)[0] == 5
    assert advance(first, "first", 0, 100)[0] == 6
    assert advance(first, "first", 0, 99) == (0, first, 0, 3, True)
    assert advance(first, "first", 1, 99) == (0, first, 0, 4, True)
    assert advance(first, "first", 5, 100)[0] == 4
    assert owner.publish((*key, "replacement", 200, True, 3))[0] == 4
    assert advance(first, "first", 3, 100)[0] == 3
    assert advance(first, "first", 4) == (0, first, first, 0, True)
    code, second, _, _, _ = owner.publish((*key, "second", 200, True, 3))
    assert code == 0 and second != first
    assert advance(first, "first", 1)[0] == 2
    assert advance(second, "second", 1, 2)[3] == 4
    assert advance(second, "second", 3, 200)[3:] == (2, False)
    assert owner.invalidate(False) == (0, (second,))
    assert owner.lookup(key)[0] == 1
    assert owner.invalidate(True) == (0, ())
    assert owner.publish((*key, "closed", 200, True, 3))[0] == 3


def test_native_pending_control_timer_renewal_and_join(native_module):
    async def run():
        bridge = NativeResidentBridge(AsyncOwner())
        route = ControlRoute("fixture", "socket", control_scope_key="fixture")
        delivered = []
        ready = asyncio.Event()
        async def deliver(value):
            delivered.append(value)
            ready.set()
            return True
        requests = NativeControlRequests(native_module, bridge.open_timer_scope(), deliver)
        try:
            request = PendingControlRequest("first", "model_switch", "fixture", route,
                expires_at=datetime.now(timezone.utc) + timedelta(seconds=60),
                payload={"stage": "think"}, context_sensitive=True,
                expired_delivery=ControlDelivery("interactive_expire", route=route))
            requests.put(request)
            assert requests.model_state(request) == ("think", False)
            assert requests.begin_model(request)
            assert requests.model_state(request) == ("executing", False)
            request.expires_at = datetime.now(timezone.utc) + timedelta(milliseconds=100)
            requests.put(request)  # executing renewal; no timer, no expiry
            await asyncio.sleep(.15)
            assert requests.is_current(request) and not delivered
            assert requests.require_model_compact(request)
            await asyncio.wait_for(ready.wait(), 5)
            assert delivered == [request.expired_delivery]
            assert not requests.is_current(request)
            assert requests.model_state(request) is None
            replacement = PendingControlRequest("next", "model_switch", "fixture", route,
                expires_at=datetime.now(timezone.utc) + timedelta(seconds=60), payload={"stage": "confirm"})
            requests.put(replacement)
            await requests.expire(request)
            assert requests.is_current(replacement)
            assert not requests.begin_model(request)
            assert requests.confirm_model(replacement)
            assert requests.model_state(replacement) == ("think", True)
        finally:
            requests.close()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]

    asyncio.run(run())


def test_native_model_selection_commit_contract(native_module):
    commit = native_module.ModelSelectionCommit(("old", "new", "high", "identity", 7))
    assert commit.settle(5)[0] == 1
    assert commit.authorize(("old", "identity", 7))[0] == 1
    assert commit.settle(2) == (0, True, False, False, False)
    assert commit.settle(3) == (0, True, True, False, False)
    for mismatch in (("other", "identity", 7), ("old", "new-digest", 7), ("old", "identity", 8)):
        assert commit.authorize(mismatch) == (2, True, True, False, False)
    assert commit.settle(6) == (0, True, True, False, False)
    assert commit.authorize(("old", "identity", 7))[0] == 1

    commit = native_module.ModelSelectionCommit(("old", "new", "high", "identity", 7))
    assert commit.settle(0) == (0, False, False, False, False)
    assert commit.settle(3) == (0, False, True, False, False)
    assert commit.authorize(("old", "identity", 7)) == (0, False, True, False, False)
    assert commit.settle(5)[0] == 1
    assert commit.settle(4) == (0, False, True, True, False)
    assert commit.settle(5) == (0, False, True, True, True)
