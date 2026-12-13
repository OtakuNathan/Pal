"""Joined FF owner work with original channel and package events."""
from __future__ import annotations

import asyncio
import json

import pytest

from pal.channel.ingress import ChannelIngressCompiler
from pal.channel.runtime import ChannelRuntime
from pal.channel.source import ChannelEventSource
from tests.legacy_host.native_bridge import NativeResidentBridge
from tests.legacy_host.native_event_owner import NativeEventOwner
from pal.foundation import EventEnvelope
from pal.shared import EventKind
from tests.core_factory import build_context, build_core
from tests.test_native_event_owner import input_event
from tests.test_native_live_bridge import AsyncOwner, native_module, observation, until  # noqa: F401
from tests.test_native_timers import read_until


def event(kind, identity):
    return EventEnvelope(event_id=identity, event_kind=kind, source_kind="fixture", payload=identity)


@pytest.mark.parametrize("direct", [False, True])
def test_real_channel_source_native_retry_control_and_user_priority(native_module, direct):
    async def run():
        context = build_context()
        channel = ChannelRuntime()
        context.event_source_registry.attach("channel", ChannelEventSource(channel))
        business = AsyncOwner(); business.generate_release.clear()
        prepared = []; attempts = []; controlled = asyncio.Event()
        async def prepare(envelope):
            prepared.append(envelope.event.event_id)
            return ChannelIngressCompiler().compile(envelope)
        def submit(envelope):
            result = bridge.post_user(envelope.event.event_id, 'hello', "binding")
            attempts.append((envelope.event.event_id, result))
            return result
        class Handler:
            def can_handle(self, kind): return True
            async def handle(self, envelope, context):
                assert envelope.event_id == "control"
                controlled.set()
                return []
        context.event_handler_registry.register(EventKind.CONTROL_ACTION, Handler(), owner=None, module_id="fixture")
        owner = NativeEventOwner(context, prepare_user=prepare, submit_user=submit)
        bridge = NativeResidentBridge(business, queued_users=1, queued_events=4, event_owner=owner)
        channel.mailbox.on_put = bridge.notify_sources
        if direct:
            def offer(envelope):
                status = bridge.post_event(envelope)
                assert status in {"queued", "full"}
                return status == "queued"
            channel.bind_ingress(offer)
        try:
            channel.emit(input_event("opening").payload)
            assert channel.mailbox.has_pending() != direct
            await asyncio.wait_for(business.generating.wait(), 5)
            channel.emit(input_event("waiting-1").payload)
            channel.emit(input_event("waiting-2").payload)
            channel.mailbox.put(event(EventKind.CONTROL_ACTION, "control"))
            await asyncio.wait_for(controlled.wait(), 5)
            assert ("waiting-2", "full") in attempts
            assert prepared == ["opening", "waiting-1", "waiting-2"]
            assert await bridge.offer_background_observation(observation()) is None
            business.generate_release.set()
            await until(bridge, lambda s: s["phase"] == "idle" and not s["pending_users"] and not s["owner_work_active"])
            assert ("waiting-2", "queued") in attempts
            assert prepared.count("waiting-2") == 1
            assert not owner._owned
        finally:
            business.generate_release.set()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]
            context.execution_runtime.shutdown()
    asyncio.run(run())


def test_native_timer_callback_serialized_with_event_and_join_discards_waiting(native_module):
    async def run():
        context = build_context()
        started = asyncio.Event(); release = asyncio.Event(); fired = asyncio.Event(); cancelled = []
        seen = []
        class Handler:
            def can_handle(self, kind): return True
            async def handle(self, event, context):
                seen.append(event.event_id)
                if event.event_id == "hold":
                    started.set()
                    await release.wait()
                return []
        context.event_handler_registry.register("fixture", Handler(), owner=None, module_id="fixture")
        async def prepare(envelope): return envelope
        owner = NativeEventOwner(context, prepare_user=prepare, submit_user=lambda _: "queued")
        bridge = NativeResidentBridge(AsyncOwner(), queued_events=2, event_owner=owner)
        scope = bridge.open_timer_scope()
        try:
            assert bridge.post_event(event("fixture", "hold")) == "queued"
            await asyncio.wait_for(started.wait(), 5)
            async def cancel_callback(): cancelled.append(True)
            async def callback():
                seen.append("timer")
                async def replacement():
                    seen.append("replacement")
                    fired.set()
                scope.schedule(0, replacement)
            cancelled_handle = scope.schedule(0, cancel_callback)
            scope.schedule(0, callback)
            async with asyncio.timeout(5):
                while len(bridge.timers._native_due) != 2:
                    await asyncio.sleep(0.001)
            assert seen == ["hold"]
            cancelled_handle.cancel()
            release.set()
            await asyncio.wait_for(fired.wait(), 5)
            assert seen == ["hold", "timer", "replacement"] and not cancelled
            await until(bridge, lambda s: not s["owner_work_active"])
            # A second joined owner task cannot be destroyed under its handler.
            started.clear(); release.clear()
            assert bridge.post_event(event("fixture", "hold")) == "queued"
            await asyncio.wait_for(started.wait(), 5)
            # Active dispatch reserves the remaining derived capacity. The
            # direct offer is refused, not silently retained by Python.
            assert bridge.post_event(event("fixture", "unadmitted")) == "full"
            closing = asyncio.create_task(bridge.close())
            await asyncio.sleep(0)
            assert not closing.done()
            release.set()
            assert (await asyncio.wait_for(closing, 5))["clean"]
            assert not owner._owned and not bridge.timers.pending_receipts
        finally:
            release.set()
            await asyncio.wait_for(bridge.close(), 5)
            context.execution_runtime.shutdown()
    asyncio.run(run())


def test_real_package_source_native_scan_at_capacity_one(native_module):
    from pal.execution import register_with_core
    from pal.memory.service import MemoryService
    from pal.packages.notifications import PackageCompletionSource

    async def run():
        core = build_core()
        register_with_core(core.context)
        core.context.port_registry["memory:memory"] = MemoryService()
        business = AsyncOwner()
        async def prepare(envelope): return envelope
        owner = NativeEventOwner(core.context, prepare_user=prepare, submit_user=lambda _: "queued")
        bridge = NativeResidentBridge(business, queued_events=1, event_owner=owner)
        host = core.control_runtime
        host.delivery_binding_for_turn = lambda turn_id: observation().delivery_binding
        host.can_start_background_turn = lambda **_kw: bridge.snapshot()["background_admission"] == "eligible"
        host.offer_background_observation = bridge.offer_background_observation
        host.notify_ready = bridge.notify_sources
        source = PackageCompletionSource(core.context)
        try:
            notify = source.notifier("initiating-turn")
            assert notify is not None
            notify({"job_id": "job1", "status": "ready"})
            notify({"job_id": "job2", "status": "ready"})
            async with asyncio.timeout(5):
                while source.pending:
                    await asyncio.sleep(0.001)
            assert [args[0] for op, args in business.operations if op == "open_background"] == ["package:job1:completed", "package:job2:completed"]
            assert not core.state.turn_tasks and core.state.scheduler.state.owner is None
        finally:
            source.close()
            assert (await asyncio.wait_for(bridge.close(), 5))["clean"]
            core.close()
            core.context.execution_runtime.shutdown()
    asyncio.run(run())


def test_owner_work_attempt_identity_and_discard_at_shutdown(native_module):
    session = native_module.LiveSession(1, 2, True, True)
    assert session.notify_sources()
    assert not session.complete_owner_work("1", '{"status":"ok"}')
    notices = read_until(session, lambda values: any(n["type"] == "owner_work" for n in values))
    request, = [n for n in notices if n["type"] == "owner_work"]
    assert request["operation"] == "scan_sources" and request["capacity"] == 2
    session.request_stop()
    assert session.complete_owner_work(request["attempt"], json.dumps({"status":"ok", "events":[{"reference":"1", "kind":"user"}, {"reference":"2", "kind":"ordinary"}], "more": False, "unscanned_users_possible": False}))
    assert not session.complete_owner_work(request["attempt"], '{"status":"ok"}')
    notices = read_until(session, lambda values: any(n["type"] == "stopped" for n in values))
    assert [n["reference"] for n in notices if n["type"] == "discard_owner_event"] == ["1", "2"]
    assert json.loads(session.join_json())["clean"]
