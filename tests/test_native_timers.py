"""Real native FF/libuv deadlines through the Portal owner bridge."""
from __future__ import annotations

import asyncio
from datetime import datetime, timedelta, timezone
import json
import select
import time

import pytest

from pal.control.contracts import ControlDelivery, ControlRoute
from pal.core.contracts import PendingControlRequest
from tests.legacy_host.control_requests import ControlRequests
from pal.core.module_registry import MODULE_TIER_DETACHABLE, ModuleHandle
from tests.legacy_host.native_bridge import NativeResidentBridge
from tests.core_factory import build_context
from tests.test_native_live_bridge import AsyncOwner, native_module  # noqa: F401 - shared opt-in fixture


def read_until(session, predicate, timeout=5):
    deadline = time.monotonic() + timeout
    notices = []
    while not predicate(notices):
        remaining = deadline - time.monotonic()
        assert remaining > 0 and select.select([session.wake_fd()], [], [], remaining)[0], notices
        notices.extend(json.loads(session.drain_json()))
    return notices


def timers(notices):
    return [(item["reference"], item["status"]) for item in notices if item["type"] == "timer"]


def test_native_deadline_receipt_reserves_capacity_until_owner_ack(native_module):
    session = native_module.LiveSession(1, 1, False, True)
    assert session.schedule_timer("0", "0") == "invalid"
    assert session.schedule_timer("1", "-1") == "invalid"
    assert session.schedule_timer("1", "18446744073709551615") == "invalid"
    assert session.schedule_timer("1", "0") == "queued"
    assert not session.ack_timer("1")  # not exposed yet
    seen = read_until(session, lambda records: bool(timers(records)))
    assert timers(seen) == [("1", "due")]
    assert not session.cancel_timer("1")
    assert session.schedule_timer("2", "0") == "full"
    assert session.ack_timer("1") and not session.ack_timer("1")
    assert session.schedule_timer("1", "0") == "invalid"  # no identity reuse
    assert session.schedule_timer("2", "60000") == "queued"
    assert session.cancel_timer("2")
    seen = read_until(session, lambda records: bool(timers(records)))
    assert timers(seen) == [("2", "cancelled")]
    assert session.ack_timer("2")
    assert session.schedule_timer("3", "60000") == "queued"
    session.request_stop()
    seen = read_until(session, lambda records: any(item["type"] == "stopped" for item in records))
    assert timers(seen) == [("3", "shutdown")]
    assert session.ack_timer("3")
    assert json.loads(session.join_json())["clean"]
    assert session.schedule_timer("4", "0") == "closed"


def test_native_deadline_order_independent_of_ordinary_ingress_capacity(native_module):
    session = native_module.LiveSession(1, 4, False, True)
    start = time.monotonic()
    assert session.schedule_timer("1", "120") == "queued"
    assert session.schedule_timer("2", "20") == "queued"
    assert session.schedule_timer("3", "70") == "queued"
    assert session.schedule_timer("4", "60000") == "queued"
    # Ordinary ingress transfer may consume its own quota, but a transferred
    # timer's cancellation does not depend on that quota.
    for index in range(20):
        session.barrier(f"hold-{index}", True)
    assert session.cancel_timer("4")
    seen = read_until(session, lambda records: len(timers(records)) == 4)
    assert [(ref, status) for ref, status in timers(seen) if status == "due"] == [
        ("2", "due"), ("3", "due"), ("1", "due")]
    assert ("4", "cancelled") in timers(seen)
    assert time.monotonic() - start >= 0.12  # never fires before deadline
    for ref, _ in timers(seen):
        assert session.ack_timer(ref)
    session.request_stop()
    read_until(session, lambda records: any(item["type"] == "stopped" for item in records))
    assert json.loads(session.join_json())["clean"]


async def until_changed(bridge, predicate):
    changed = asyncio.Event()
    bridge.on_changed = changed.set
    async with asyncio.timeout(5):
        while not predicate():
            changed.clear()
            await changed.wait()


def test_native_timer_wakes_service_owner_while_model_effect_is_pending(native_module):
    async def run():
        owner = AsyncOwner(); owner.generate_release.clear()
        bridge = NativeResidentBridge(owner)
        scope = bridge.open_timer_scope()
        fired = asyncio.Event()
        try:
            assert bridge.post_user("chat", "hello", "binding") == "queued"
            await asyncio.wait_for(owner.generating.wait(), 5)
            async def wake():
                assert bridge.snapshot()["phase"] == "running"
                owner.generate_release.set()
                fired.set()
            handle = scope.schedule(0.01, wake)
            await asyncio.wait_for(fired.wait(), 5)
            assert not handle.pending
            await asyncio.wait_for(owner.closed.wait(), 5)
            await until_changed(bridge, lambda: bridge.snapshot()["phase"] == "idle")
        finally:
            owner.generate_release.set()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]
    asyncio.run(run())


def test_native_timer_scope_cancel_after_due_and_module_replacement(native_module):
    async def run():
        owner = AsyncOwner()
        context = build_context()
        bridge = NativeResidentBridge(owner, module_registry=context.module_registry)
        first_started = asyncio.Event(); release = asyncio.Event(); successor_ran = asyncio.Event()
        seen = []
        blocker_scope = bridge.open_timer_scope()
        async def blocker():
            first_started.set()
            await release.wait()
        async def old_callback():
            seen.append("retired")
        async def successor_callback():
            seen.append("successor")
            successor_ran.set()
        try:
            blocker_scope.schedule(0, blocker)
            await asyncio.wait_for(first_started.wait(), 5)
            old_scope = bridge.open_timer_scope()
            old = ModuleHandle("timer-test", MODULE_TIER_DETACHABLE, timer_scope=old_scope)
            context.register_module(old)
            handle = old_scope.schedule(0, old_callback)
            # Native due has reached the owner FIFO, but the preceding callback
            # is still in progress. Withdrawal must cancel precisely this old
            # generation, even after the native deadline has fired.
            await until_changed(bridge, lambda: handle in bridge.timers._ready)
            assert handle.pending
            context.unregister_module(old)
            assert not handle.pending
            new_scope = bridge.open_timer_scope()
            new = ModuleHandle("timer-test", MODULE_TIER_DETACHABLE, timer_scope=new_scope)
            context.register_module(new)
            new_scope.schedule(0, successor_callback)
            context.withdraw_module_control(old)
            release.set()
            await asyncio.wait_for(successor_ran.wait(), 5)
            assert seen == ["successor"]
        finally:
            release.set()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]
            context.execution_runtime.shutdown()
    asyncio.run(run())



def test_native_timer_worker_facade_marshals_to_business_owner(native_module):
    async def run():
        owner = AsyncOwner()
        bridge = NativeResidentBridge(owner)
        called = asyncio.Event()
        scope = bridge.open_timer_scope()

        async def callback():
            called.set()

        try:
            handle = await asyncio.wait_for(asyncio.to_thread(scope.schedule, 60, callback), 5)
            assert handle.pending
            await asyncio.wait_for(asyncio.to_thread(handle.cancel), 5)
            assert not handle.pending
            await asyncio.wait_for(asyncio.to_thread(scope.close), 5)
            assert not called.is_set()
        finally:
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]

    asyncio.run(run())

@pytest.mark.parametrize("native_owner", [False, True])
def test_native_timer_control_request_renewal_and_execution_suspend(native_module, native_owner):
    async def run():
        bridge = NativeResidentBridge(AsyncOwner())
        route = ControlRoute("test", "socket", control_scope_key="test:native")
        delivered = []; delivery_seen = asyncio.Event()
        blocker_started = asyncio.Event(); release_blocker = asyncio.Event()
        async def deliver(delivery):
            delivered.append(delivery)
            delivery_seen.set()
            return True
        async def blocker():
            blocker_started.set()
            await release_blocker.wait()
        from tests.legacy_host.native_control_requests import NativeControlRequests
        requests = (NativeControlRequests(native_module, bridge.open_timer_scope(), deliver)
                    if native_owner else ControlRequests({}, bridge.open_timer_scope(), deliver))
        try:
            bridge.open_timer_scope().schedule(0, blocker)
            await asyncio.wait_for(blocker_started.wait(), 5)
            request = PendingControlRequest("confirmation", "confirm", route.control_scope_key, route,
                expires_at=datetime.now(timezone.utc), expired_delivery=ControlDelivery("interactive_expire", route=route))
            requests.put(request)
            old_timer = (next(iter(requests._payloads.values())).timer if native_owner
                         else requests._expirations[(route.control_scope_key, "confirm")])
            await until_changed(bridge, lambda: old_timer in bridge.timers._ready)
            # Renewal withdraws the already-exposed native callback.
            request.expires_at = datetime.now(timezone.utc) + timedelta(seconds=60)
            requests.put(request)
            assert requests.is_current(request) and not old_timer.pending
            requests.set_executing(request, True)
            release_blocker.set()
            await until_changed(bridge, lambda: bridge.timers.pending_receipts == 0)
            assert requests.is_current(request) and not delivered
            request.expires_at = datetime.now(timezone.utc)
            requests.set_executing(request, False)
            await asyncio.wait_for(delivery_seen.wait(), 5)
            assert requests.get(route.control_scope_key, "confirm") is None
            assert delivered == [request.expired_delivery]
        finally:
            release_blocker.set(); requests.close()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]
    asyncio.run(run())


def test_native_timer_failure_does_not_stop_successor_and_shutdown_joins_running_callback(native_module):
    async def run():
        diagnostics = []
        bridge = NativeResidentBridge(AsyncOwner(), record_diagnostic=lambda kind, payload: diagnostics.append((kind, payload)))
        scope = bridge.open_timer_scope()
        started = asyncio.Event(); release = asyncio.Event(); unexpected = []
        async def fail():
            raise ValueError("timer callback failed")
        async def hold():
            started.set()
            await release.wait()
        async def late():
            unexpected.append(True)
        try:
            scope.schedule(0, fail)
            scope.schedule(0, hold)
            future = scope.schedule(60, late)
            await asyncio.wait_for(started.wait(), 5)
            assert diagnostics[0][0] == "runtime.timer.failed"
            assert "timer callback failed" in diagnostics[0][1]["error"]
            closing = asyncio.create_task(bridge.close())
            await asyncio.wait_for(asyncio.shield(bridge._stopped), 5)
            assert not closing.done() and not future.pending
            release.set()
            assert (await asyncio.wait_for(closing, 5))["clean"]
            assert not unexpected and bridge.timers.pending_receipts == 0
        finally:
            release.set()
            await asyncio.wait_for(bridge.close(), 5)
    asyncio.run(run())
