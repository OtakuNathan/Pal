"""Business event owner effects for the bounded native dispatch contract."""
import asyncio

from pal.channel.ingress import ChannelIngressCompiler
from pal.channel.runtime import ChannelRuntime
from pal.channel.source import ChannelEventSource
from pal.core.module_registry import MODULE_TIER_DETACHABLE, ModuleHandle
from pal.core.native_event_owner import NativeEventOwner
from pal.foundation import EventEnvelope
from pal.shared import ChannelEnvelope, EndpointConfig, EventKind, ResponseHandle
from tests.core_factory import build_context


def input_event(identity):
    event = EventEnvelope(event_id=identity, event_kind=EventKind.USER_MESSAGE,
        source_kind="channel", payload={"text": "hello", "request_id": identity})
    return EventEnvelope(event_kind=EventKind.USER_MESSAGE, source_kind="channel", payload=
        ChannelEnvelope(event, EndpointConfig("endpoint", "fixture", "binding"), ResponseHandle("endpoint", {"message_id": identity})))


def test_native_event_owner_bounded_scan_and_user_retry_preserve_exact_input():
    async def run():
        context = build_context()
        channel = ChannelRuntime()
        context.event_source_registry.attach("channel", ChannelEventSource(channel))
        prepared = []; submitted = []
        async def prepare(envelope):
            value = ChannelIngressCompiler().compile(envelope)
            prepared.append(value)
            return value
        def submit(envelope):
            submitted.append(envelope)
            return "full" if len(submitted) == 1 else "queued"
        owner = NativeEventOwner(context, prepare_user=prepare, submit_user=submit)
        try:
            for index in range(3):
                channel.mailbox.put(input_event(f"msg-{index}"))
            batch = owner.scan(2)
            assert len(batch.events) == 2 and all(ref.kind == "user" for ref in batch.events) and batch.more
            assert batch.unscanned_users_possible
            assert channel.mailbox.has_pending()
            first = batch.events[0].reference
            assert (await owner.dispatch(first, 0)).disposition == "retry"
            assert (await owner.dispatch(first, 0)).disposition == "settled"
            assert (await owner.dispatch(first, 0)).disposition == "refused"
            assert len(prepared) == 1 and submitted[0] is submitted[1]
            assert prepared[0].event.event_id == "msg-0" and prepared[0].opening_delivery_binding is not None
            assert (await owner.dispatch(batch.events[1].reference, 0)).disposition == "settled"
            tail = owner.scan(2)
            assert len(tail.events) == 1
            assert not tail.unscanned_users_possible
            assert (await owner.dispatch(tail.events[0].reference, 0)).disposition == "settled"
            assert not owner.scan(2).events and not channel.mailbox.has_pending()
            assert owner.release_unadmitted() == 0
        finally:
            context.execution_runtime.shutdown()
    asyncio.run(run())


def test_native_event_owner_preserves_legacy_batch_and_derived_overflow():
    async def run():
        context = build_context()
        class Legacy:
            source_id = "legacy"
            def __init__(self): self.pending = [EventEnvelope(event_id=f"legacy-{i}", event_kind="fixture", source_kind="legacy", payload=i) for i in range(3)]
            def prepare(self, context): return bool(self.pending)
            def drain(self, context): result, self.pending = self.pending, []; return result
        source = Legacy()
        context.event_source_registry.attach("legacy", source)
        invoked = []
        class Handler:
            def can_handle(self, kind): return True
            async def handle(self, event, context):
                invoked.append(event.event_id)
                return [EventEnvelope(event_kind="derived", source_kind="legacy", payload=index) for index in range(3)] if event.payload == 0 else []
        handle = ModuleHandle("handler", MODULE_TIER_DETACHABLE)
        context.register_module(handle)
        context.event_handler_registry.register("fixture", Handler(), owner=handle)
        async def prepare(envelope): return envelope
        owner = NativeEventOwner(context, prepare_user=prepare, submit_user=lambda envelope: "queued")
        try:
            one = owner.scan(1)
            assert len(one.events) == 1 and one.more and not source.pending
            result = await owner.dispatch(one.events[0].reference, 1)
            assert result.disposition == "settled" and len(result.derived.events) == 1 and result.derived.more
            assert (await owner.dispatch(result.derived.events[0].reference, 0)).disposition == "settled"
            rest = owner.scan(5)
            assert len(rest.events) == 4
            # Withdrawal after transfer: resolve the exact current handler at dispatch.
            context.unregister_module(handle)
            for ref in rest.events:
                assert (await owner.dispatch(ref.reference, 0)).disposition == "settled"
            assert invoked == ["legacy-0"]
            assert not owner.scan(5).events and owner.release_unadmitted() == 0
        finally:
            context.execution_runtime.shutdown()
    asyncio.run(run())


def test_failed_source_scan_retains_previously_transferred_business_events():
    context = build_context()
    channel = ChannelRuntime()
    context.event_source_registry.attach("channel", ChannelEventSource(channel))
    class Failed:
        source_id = "failure"
        def prepare(self, context): raise RuntimeError("source unavailable")
        def drain(self, context): return []
    failed = Failed()
    context.event_source_registry.attach("failure", failed)
    async def prepare(envelope): return envelope
    owner = NativeEventOwner(context, prepare_user=prepare, submit_user=lambda envelope: "queued")
    try:
        channel.mailbox.put(input_event("preserved"))
        try:
            owner.scan(2)
        except RuntimeError as error:
            assert "source unavailable" in str(error)
        else:
            raise AssertionError("source fault was suppressed")
        assert not channel.mailbox.has_pending()
        context.event_source_registry.detach_module("failure", expected_sources=(failed,))
        batch = owner.scan(1)
        assert len(batch.events) == 1 and batch.events[0].kind == "user"
        assert owner.release_unadmitted() == 1
    finally:
        context.execution_runtime.shutdown()
