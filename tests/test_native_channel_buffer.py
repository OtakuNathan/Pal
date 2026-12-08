"""Native delivery buffer: ordered text ownership and independent legacy parity."""
from __future__ import annotations

import random
import threading
from unittest.mock import Mock
from types import SimpleNamespace

import pytest

from pal.channel.contracts import (
    ChannelDeliveryError, ChannelStreamUpdate, EndpointConfig, QueuedAttachment,
    QueuedReply, QueuedStatus, QueuedStreamUpdate, ResponseHandle, TurnDeliveryBinding,
)
from pal.channel.lifecycle import EndpointHubInvariantError
from pal.channel.native_buffer import NativeDeliveryBuffer, NativeFallbackQueue, native_delivery_buffer_factory
from pal.channel.native_hub import NativeHubDirectory, native_endpoint_hub_factory
from pal.channel.runtime import ChannelEndpointHub, ChannelRuntime
from pal.foundation import AttachmentSpec
from tests.test_channel_lifecycle import _endpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


def comparable(hub):
    return (hub.next_sequence, hub.buffered_text_bytes, hub.overflowed,
            [(row.sequence, row.delivery_kind, row.delivery_id, row.item, row.text_bytes) for row in hub.buffer])


@pytest.mark.parametrize("seed", range(8))
def test_native_buffer_differential_against_legacy(native_module, seed):
    rng = random.Random(seed)
    endpoint = EndpointConfig("fixture", "demo", "private")
    handles = [ResponseHandle("fixture", {"request_id": "a", "integer": 1}),
               ResponseHandle("fixture", {"integer": True, "request_id": "a"}),
               ResponseHandle("fixture", {"request_id": "b"})]
    legacy = ChannelEndpointHub("fixture")
    native = ChannelEndpointHub("fixture", buffer=NativeDeliveryBuffer(native_module))
    texts = ("", "hi", "你好", "a\0b", "🦆")
    for n in range(250):
        operation = rng.randrange(10)
        if operation < 7:
            kind = rng.choice(("reply", "stream", "stream", "stream", "status", "status", "attachment"))
            handle = rng.choice(handles)
            item_id = f"id-{n}"
            attempts = rng.randrange(4)
            if kind == "reply":
                item = QueuedReply(item_id, handle, endpoint, rng.choice(texts), tag="fixture", payload={"check": n}, attempts=attempts)
            elif kind == "stream":
                update = ChannelStreamUpdate(kind=rng.choice(("text_delta", "text_delta", "reasoning_delta", "done")),
                                             text=rng.choice(texts), reasoning_text=rng.choice(texts),
                                             finish_reason="stop")
                item = QueuedStreamUpdate(item_id, handle, endpoint, update, attempts=attempts)
            elif kind == "status":
                item = QueuedStatus(item_id, handle, endpoint,
                                    rng.choice(("typing_start", "working_stop", "llm_waiting", "control_catalog", "other")),
                                    {"turn_id": rng.choice((None, "one", "two", "")), "text": rng.choice(texts)},
                                    attempts=attempts)
            else:
                item = QueuedAttachment(item_id, handle, endpoint, AttachmentSpec("/private-fixture/no-file", caption="opaque"),
                                        attempts=attempts)
            # The public delivery id and the item id can differ in a retained
            # migration fixture; coalescing retains the exact legacy identity.
            delivery_id = item_id if n % 5 else f"delivery-{n}"
            legacy.append(kind, delivery_id, item)
            native.append(kind, delivery_id, item)
        elif operation == 7 and legacy.buffer:
            previous = legacy.popleft()
            actual = native.popleft()
            assert (actual.sequence, actual.delivery_id, actual.item) == (previous.sequence, previous.delivery_id, previous.item)
        elif operation == 8:
            handle = rng.choice(handles)
            legacy.discard_streams(handle)
            native.discard_streams(handle)
        else:
            legacy.reset_buffer_pressure()
            native.reset_buffer_pressure()
        assert comparable(native) == comparable(legacy), (seed, n)


def test_native_buffer_pressure_coalesce_and_exact_head(native_module):
    endpoint = EndpointConfig("fixture", "demo", "private")
    handle = ResponseHandle("fixture")
    hub = ChannelEndpointHub("fixture", buffer=NativeDeliveryBuffer(native_module, limits=(1, 5)))
    def delta(identifier, text, attempts):
        return QueuedStreamUpdate(identifier, handle, endpoint, ChannelStreamUpdate(text=text), attempts=attempts)

    hub.append("stream", "one", delta("one", "abc", 1))
    before = hub.buffer[0]
    hub.append("stream", "two", delta("two", "你好", 3))
    current = hub.buffer[0]
    assert len(hub.buffer) == 1 and hub.buffered_text_bytes == 9 and hub.overflowed
    assert current.sequence == before.sequence and current.queued_at == before.queued_at
    assert current.item.update.text == "abc你好" and current.item.attempts == 3
    assert current.native_slot_version != before.native_slot_version
    with pytest.raises(EndpointHubInvariantError, match="stale"):
        hub.popleft(expected=before)
    assert hub.buffer[0] == current
    assert hub.popleft(expected=current).item == current.item
    assert not hub.buffer and hub.overflowed
    hub.reset_buffer_pressure()
    assert not hub.overflowed


def test_native_buffer_refuses_invalid_discard_and_stale_append(native_module):
    owner = native_module.ChannelDeliveryBuffer(1, (2, 10))
    assert owner.tail() == (0, (0, 1, 0, 0, False), 0)
    input_row = (1, 0, "one", "one", "", 1.0, "text", "", 0, 0, False)
    assert owner.append((0, input_row, False, False))[0] == 0
    view = owner.snapshot()
    assert owner.append((0, input_row, False, False))[0] == 2
    assert owner.discard_streams((1, (1,)))[0] == 1
    assert owner.snapshot() == view


@pytest.mark.parametrize("directory", [False, True])
def test_native_channel_buffer_cancellation_retains_unrelated_delivery(native_module, directory):
    runtime = ChannelRuntime(hub_lifecycle_factory=None if directory else native_endpoint_hub_factory(native_module),
                             native_hub_directory=NativeHubDirectory(native_module) if directory else None,
                             hub_buffer_factory=native_delivery_buffer_factory(native_module),
                             native_fallback_module=native_module)
    endpoint = _endpoint("fixture")
    runtime.register_endpoint(endpoint)
    hub = runtime.get_endpoint_hub("fixture")
    assert hub is not None and isinstance(hub.buffer, NativeDeliveryBuffer)
    handle = ResponseHandle("fixture", {"request_id": "cancelled"})
    other = ResponseHandle("fixture", {"request_id": "other"})
    discarded = QueuedStreamUpdate("cancelled", handle, endpoint.endpoint, ChannelStreamUpdate(text="first"))
    retained = QueuedStreamUpdate("retained", other, endpoint.endpoint, ChannelStreamUpdate(text="second"))
    reply = QueuedReply("reply", handle, endpoint.endpoint, "terminal")
    runtime.stream_update_outbox.append(discarded)
    runtime.stream_update_outbox.append(retained)
    hub.append("stream", "cancelled", discarded)
    hub.append("stream", "retained", retained)
    hub.append("reply", "reply", reply)
    endpoint.abort_stream = Mock(side_effect=ChannelDeliveryError("blocked", reason="transport_backpressure"))
    with pytest.raises(ChannelDeliveryError):
        runtime.abort_stream(handle)
    assert [row.item for row in hub.buffer] == [retained, reply]
    assert list(runtime.stream_update_outbox) == [retained]
    assert hub.buffered_text_bytes == len("secondterminal")


@pytest.mark.parametrize("directory", [False, True])
def test_native_channel_buffer_survives_physical_hub_removal(native_module, directory):
    runtime = ChannelRuntime(hub_lifecycle_factory=None if directory else native_endpoint_hub_factory(native_module),
                             native_hub_directory=NativeHubDirectory(native_module) if directory else None,
                             hub_buffer_factory=native_delivery_buffer_factory(native_module))
    origin = runtime.ensure_endpoint_hub("origin", provider_id="demo")
    recovery = runtime.ensure_endpoint_hub("recovery", provider_id="socket")
    runtime.set_recovery_endpoint("recovery")
    endpoint = EndpointConfig("origin", "demo", "private")
    item = QueuedReply("reply", ResponseHandle("origin"), endpoint, "private queued text")
    origin.append("reply", item.reply_id, item)
    assert runtime.remove_endpoint_hub("origin")
    assert runtime.get_endpoint_hub("origin") is None
    assert [row.item for row in recovery.buffer] == [item]
    assert recovery.buffered_text_bytes == len(item.text)


@pytest.mark.parametrize("committed", [False, True])
def test_native_buffer_boundary_failure_keeps_unresolved_payload(native_module, committed):
    endpoint = EndpointConfig("fixture", "demo", "private")
    underlying = native_module.ChannelDeliveryBuffer(1, (10, 1024))

    class FailedReceipt:
        def tail(self):
            return underlying.tail()

        def append(self, value):
            if committed:
                assert underlying.append(value)[0] == 0
            raise RuntimeError("lost mutation receipt")

    buffer = NativeDeliveryBuffer(SimpleNamespace(ChannelDeliveryBuffer=lambda *_: FailedReceipt()))
    item = QueuedReply("reply", ResponseHandle("fixture"), endpoint, "fixture")
    with pytest.raises(RuntimeError, match="lost mutation receipt"):
        buffer.append("reply", item.reply_id, item)
    if committed:
        assert underlying.tail()[1][2] == 1
        assert len(buffer._payloads) == 1
        with pytest.raises(EndpointHubInvariantError, match="unresolved mutation receipt"):
            len(buffer)
    else:
        assert not buffer._payloads and len(buffer) == 0


def test_native_buffer_foreign_owner_refusal_does_not_poison_owner(native_module):
    endpoint = EndpointConfig("fixture", "demo", "private")
    buffer = NativeDeliveryBuffer(native_module)
    item = QueuedReply("reply", ResponseHandle("fixture"), endpoint, "fixture")
    buffer.append("reply", item.reply_id, item)
    exact = buffer[0]
    errors = []

    def foreign():
        try:
            buffer.popleft(expected=exact)
        except EndpointHubInvariantError as error:
            errors.append(str(error))

    thread = threading.Thread(target=foreign)
    thread.start()
    thread.join()
    assert len(errors) == 1 and "foreign owner" in errors[0]
    assert buffer.popleft(expected=exact).item == item
    assert not buffer


def test_native_claim_keeps_head_immutable_during_append_and_cancellation(native_module):
    endpoint = EndpointConfig("fixture", "demo", "private")
    handle = ResponseHandle("fixture")
    buffer = NativeDeliveryBuffer(native_module)
    def stream(key, text):
        return QueuedStreamUpdate(key, handle, endpoint, ChannelStreamUpdate(text=text))
    buffer.append("stream", "one", stream("one", "first"))
    claimed = buffer.claim_head()
    assert claimed is not None and claimed.item.update.text == "first"
    assert buffer.claim_head() is None
    buffer.append("stream", "two", stream("two", "second"))
    buffer.append("stream", "three", stream("three", " third"))
    assert [row.item.update.text for row in buffer] == ["first", "second third"]
    with pytest.raises(EndpointHubInvariantError, match="busy"):
        buffer.popleft(expected=claimed)
    buffer.discard_streams(handle)
    # Cancellation removes only pending stream rows, never the in-flight one.
    assert [row.item.update.text for row in buffer] == ["first"]
    buffer.settle_head(claimed, accepted=False)
    again = buffer.claim_head()
    assert again is not None and again.item == claimed.item
    assert again.native_claim_ticket != claimed.native_claim_ticket
    with pytest.raises(EndpointHubInvariantError, match="no exact claim"):
        buffer.settle_head(claimed, accepted=True)
    buffer.settle_head(again, accepted=True)
    assert not buffer


@pytest.mark.parametrize("directory", [False, True])
def test_native_hub_callback_reentrance_cannot_merge_into_claimed_head(native_module, monkeypatch, directory):
    runtime = ChannelRuntime(hub_lifecycle_factory=None if directory else native_endpoint_hub_factory(native_module),
                             native_hub_directory=NativeHubDirectory(native_module) if directory else None,
                             hub_buffer_factory=native_delivery_buffer_factory(native_module),
                             native_fallback_module=native_module)
    endpoint = _endpoint("fixture")
    runtime.register_endpoint(endpoint)
    hub = runtime.get_endpoint_hub("fixture")
    assert hub is not None
    handle = ResponseHandle("fixture")
    first = QueuedStreamUpdate("one", handle, endpoint.endpoint, ChannelStreamUpdate(text="first"))
    second = QueuedStreamUpdate("two", handle, endpoint.endpoint, ChannelStreamUpdate(text="second"))
    hub.append("stream", "one", first)
    seen = []

    def deliver(_endpoint, receipt):
        seen.append(receipt.item.update.text)
        if len(seen) == 1:
            hub.append("stream", "two", second)
            runtime._flush_hub(hub)
            assert seen == ["first"]
        return True

    monkeypatch.setattr(runtime, "_deliver_buffered", deliver)
    runtime._flush_hub(hub)
    assert seen == ["first", "second"] and not hub.buffer
    assert hub.buffered_text_bytes == 0


def test_native_fallback_fifo_preserves_retry_boundary_and_no_coalescing(native_module):
    runtime = ChannelRuntime(native_fallback_module=native_module)
    endpoint = EndpointConfig("missing", "demo", "private")
    handle = ResponseHandle("missing", {"request": "one"})
    binding = TurnDeliveryBinding(endpoint, handle, "private")
    first = runtime.queue_reply(binding, "first")
    second = runtime.queue_reply(binding, "second")
    assert isinstance(runtime.outbox, NativeFallbackQueue)
    assert [row.reply_id for row in runtime.outbox] == [first, second]
    runtime.flush_outbox()
    assert [(row.reply_id, row.attempts) for row in runtime.outbox] == [(first, 1), (second, 1)]
    assert len(runtime.mailbox.drain()) == 2
    assert isinstance(runtime.stream_update_outbox, NativeFallbackQueue)
    runtime.queue_stream_update(binding, ChannelStreamUpdate(text="first"))
    runtime.queue_stream_update(binding, ChannelStreamUpdate(text="second"))
    runtime.queue_status(binding, "typing_start", payload={"phase": 1})
    runtime.queue_status(binding, "typing_start", payload={"phase": 2})
    assert [row.update.text for row in runtime.stream_update_outbox] == ["first", "second"]
    assert [row.payload for row in runtime.status_outbox] == [{"phase": 1}, {"phase": 2}]
    attachment = runtime.queue_attachment(binding, AttachmentSpec("/private-fixture/no-file"))
    events = []
    sent = []

    class Adapter:
        channel_kind = "demo"
        def send(self, _handle, text):
            sent.append(text)
            if text == "first":
                runtime.queue_reply(binding, "new")
                runtime.flush_outbox()

    runtime.adapter_registry.register(Adapter())
    runtime.flush_outbox()
    events.extend(runtime.mailbox.drain())
    assert sent == ["first", "second"]
    assert [row.text for row in runtime.outbox] == ["new"]
    assert not runtime.stream_update_outbox and not runtime.status_outbox and not runtime.attachment_outbox
    assert any(event.payload.get("reply_id") == attachment and event.event_kind == "reply.failed" for event in events)
    runtime.flush_outbox()
    assert sent == ["first", "second", "new"] and not runtime.outbox


def test_native_fallback_unresolved_callback_preserves_claim_and_tail(native_module):
    runtime = ChannelRuntime(native_fallback_module=native_module)
    endpoint = _endpoint("fixture")
    binding = TurnDeliveryBinding(endpoint.endpoint, ResponseHandle("fixture"), "private")
    runtime.queue_reply(binding, "first")
    runtime.queue_reply(binding, "second")
    runtime.register_endpoint(endpoint)
    endpoint.queue_reply = Mock(side_effect=RuntimeError("lost endpoint submission receipt"))
    with pytest.raises(RuntimeError, match="lost endpoint submission receipt"):
        runtime.flush_outbox()
    assert isinstance(runtime.outbox, NativeFallbackQueue)
    # The native queue still owns both records, and the unresolved claim
    # suppresses any implicit resubmission instead of guessing the extent.
    assert runtime.outbox._buffer._owner.snapshot()[1][2] == 2
    with pytest.raises(EndpointHubInvariantError, match="unresolved mutation receipt"):
        runtime.flush_outbox()


@pytest.mark.parametrize("directory", [False, True])
def test_native_hub_explicit_transient_retention_can_be_reclaimed(native_module, monkeypatch, directory):
    runtime = ChannelRuntime(hub_lifecycle_factory=None if directory else native_endpoint_hub_factory(native_module),
                             native_hub_directory=NativeHubDirectory(native_module) if directory else None,
                             hub_buffer_factory=native_delivery_buffer_factory(native_module),
                             native_fallback_module=native_module)
    endpoint = _endpoint("fixture")
    runtime.register_endpoint(endpoint)
    hub = runtime.get_endpoint_hub("fixture")
    assert hub is not None
    item = QueuedReply("reply", ResponseHandle("fixture"), endpoint.endpoint, "fixture")
    hub.append("reply", item.reply_id, item)
    calls = []

    def deliver(_endpoint, receipt):
        calls.append(receipt.sequence)
        if len(calls) == 1:
            raise ChannelDeliveryError("transient", reason="backpressure")
        return True

    monkeypatch.setattr(runtime, "_deliver_buffered", deliver)
    runtime._flush_hub(hub)
    assert len(hub.buffer) == 1 and hub.buffer[0].item == item
    runtime._flush_hub(hub)
    assert not hub.buffer and calls == [1, 1]


def test_native_fallback_permanent_refusal_is_settled_without_retry(native_module):
    runtime = ChannelRuntime(native_fallback_module=native_module)
    binding = TurnDeliveryBinding(EndpointConfig("missing", "demo", "private"), ResponseHandle("missing"), "scope")

    class Adapter:
        channel_kind = "demo"
        def send(self, _handle, _text):
            raise ChannelDeliveryError("permanent", permanent=True, reason="fixture")

    runtime.adapter_registry.register(Adapter())
    reply = runtime.queue_reply(binding, "fixture")
    runtime.flush_outbox()
    assert not runtime.outbox
    events = runtime.mailbox.drain()
    assert len(events) == 1 and events[0].payload["reply_id"] == reply
    assert events[0].event_kind == "reply.failed" and events[0].payload["permanent"]
    runtime.flush_outbox()
    assert not runtime.mailbox.drain()


def test_native_fallback_retry_retains_exact_payload_without_facade_requeue(native_module, monkeypatch):
    import pal.channel.runtime as channel_runtime_module

    runtime = ChannelRuntime(native_fallback_module=native_module)
    binding = TurnDeliveryBinding(EndpointConfig("missing", "demo", "private"), ResponseHandle("missing"), "scope")
    first = runtime.queue_reply(binding, "first")
    second = runtime.queue_reply(binding, "second")
    owner = runtime.outbox._buffer._owner
    admitted = owner.snapshot()
    payloads = [row[1] for row in admitted[2]]
    assert len(payloads) == 2

    def forbidden(_item):
        pytest.fail("retry must not requeue a reconstructed Python payload")

    monkeypatch.setattr(runtime.outbox, "append", forbidden)
    clock = [100.0]
    monkeypatch.setattr(channel_runtime_module, "time", SimpleNamespace(monotonic=lambda: clock[0]))
    runtime.flush_outbox()
    assert [(row.reply_id, row.attempts) for row in runtime.outbox] == [(first, 1), (second, 1)]
    assert [row[1] for row in owner.snapshot()[2]] == payloads
    assert [row[0] for row in owner.snapshot()[2]] == [3, 4]
    assert len(runtime.mailbox.drain()) == 2
    clock[0] = 130.0
    runtime.flush_outbox()
    assert not runtime.mailbox.drain()
    clock[0] = 160.0
    runtime.flush_outbox()
    events = runtime.mailbox.drain()
    assert len(events) == 2 and all(event.payload["attempts"] == 3 for event in events)
    assert [row[1] for row in owner.snapshot()[2]] == payloads
    assert runtime._reported_outbox_failures == {}


def test_native_failure_report_ledger_exact_reason_expiry_and_retirement(native_module):
    owner = native_module.ChannelDeliveryBuffer(1, (10, 1024, False))
    assert owner.observe_failure(("reply", "reason", 100.0, 60.0, False)) == (0, True)
    assert owner.observe_failure(("reply", "reason", 159.0, 60.0, False)) == (0, False)
    assert owner.observe_failure(("reply", "reason", 160.0, 60.0, False)) == (0, True)
    assert owner.observe_failure(("reply", "other", 161.0, 60.0, False)) == (0, True)
    assert owner.observe_failure(("reply", "other", 0.0, 60.0, True)) == (0, True)
    assert owner.observe_failure(("reply", "other", 162.0, 60.0, False)) == (0, True)
    assert owner.forget_failure("reply") == (0, False)
    assert owner.observe_failure(("reply", "other", 163.0, 60.0, False)) == (0, True)
