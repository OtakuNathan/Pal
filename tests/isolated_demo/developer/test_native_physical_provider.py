from __future__ import annotations

import asyncio
import os
from pathlib import Path
import select
import threading

import pytest

from pal.channel.native_physical_provider import PhysicalProviderRegistry, PhysicalRegistration
from pal.channel.native_physical_queue import NativePhysicalQueue
from pal.foundation import EventEnvelope
from pal.shared.agent_io import ChannelEnvelope, EndpointConfig, ResponseHandle
from pal.shared.enums import EventKind, SourceKind


def _envelope(endpoint: str, request: str) -> ChannelEnvelope:
    return ChannelEnvelope(
        event=EventEnvelope(event_kind=EventKind.USER_MESSAGE, source_kind=SourceKind.CHANNEL,
                            payload={"text": "human fixture"}, correlation_id=request),
        endpoint=EndpointConfig(endpoint, "fixture", "private-binding"),
        response_handle=ResponseHandle(endpoint, {"request": request}),
    )


def test_physical_provider_exact_ticket_lifetime(tmp_path):
    trace = []

    class Provider:
        def __init__(self, binding, offer):
            self.binding = binding
            self.offer = offer

        def mark(self, phase):
            trace.append((self.binding.ticket, phase, threading.get_ident()))

        async def start(self):
            self.mark("start")
            assert self.offer(_envelope(self.binding.endpoint, self.binding.ticket), "actor", "ordinary text")

        async def render(self, handle, frames, kind):
            self.mark("render")
            assert handle.reply_target["request"] == self.binding.ticket
            assert frames == (("text", "answer"), ("complete", "generation", "stop"))
            assert kind == "terminal"
            await asyncio.sleep(0.01)

        async def quiesce(self):
            self.mark("quiesce")

        async def stop(self):
            self.mark("stop")

    registry = PhysicalProviderRegistry((PhysicalRegistration("fixture", "1", ("fixture",), Provider),))
    caller = threading.get_ident()
    endpoint = "endpoint"
    def open_ticket(ticket):
        return registry.open_queue(str(tmp_path), endpoint, "fixture", "fixture", "1", ticket)

    fd = open_ticket("physical-1")
    assert fd >= 0
    assert open_ticket("physical-2") < 0
    assert registry.close_queue("physical-2") == 0
    actor, request, target, body = registry.take_input("physical-1")
    assert (actor, request, body) == ("actor", "physical-1", "ordinary text")
    assert type(target) is int and target != 0
    assert registry.route_snapshot("physical-1", (request, target)) == '{"request":"physical-1"}'
    assert registry.route_snapshot("physical-2", (request, target)) is None
    assert os.read(fd, 1) == b"\x01"
    assert registry.submit("physical-1", (1, request, target, (("text", "answer"), ("complete", "generation", "stop")), 8, "terminal")) == 0
    assert select.select([fd], [], [], 2)[0] == [fd]
    assert registry.take_receipt("physical-1") == (1, 0, 8)
    assert registry.close_queue("physical-1") == 0
    assert open_ticket("physical-3") >= 0
    # A stale cleanup receipt for the old physical owner cannot touch a
    # new generation of the same endpoint.
    assert registry.close_queue("physical-1") == 0
    assert open_ticket("physical-1") < 0
    assert registry.take_input("physical-3")[1] == "physical-3"
    assert registry.close_queue("physical-3") == 0
    assert [row[1] for row in trace if row[0] == "physical-1"] == ["start", "render", "quiesce", "stop"]
    assert [row[1] for row in trace if row[0] == "physical-3"] == ["start", "quiesce", "stop"]
    for ticket in ("physical-1", "physical-3"):
        owners = {row[2] for row in trace if row[0] == ticket}
        assert len(owners) == 1 and caller not in owners


@pytest.mark.parametrize("mode", ["start", "quiesce", "stop"])
def test_physical_provider_retains_only_unjoined_cleanup(tmp_path, mode):
    trace = []

    class Provider:
        def __init__(self, binding, offer):
            self.binding = binding

        async def start(self):
            trace.append("start")
            if mode == "start":
                raise OSError("partial startup")

        async def render(self, handle, frames, kind):
            raise AssertionError("unexpected render")

        async def quiesce(self):
            trace.append("quiesce")
            if mode == "quiesce":
                raise OSError("quiesce failed")

        async def stop(self):
            trace.append("stop")
            if mode == "stop":
                raise OSError("stop failed")

    registry = PhysicalProviderRegistry((PhysicalRegistration("fixture", "1", ("fixture",), Provider),))
    def open_ticket(ticket):
        return registry.open_queue(str(tmp_path), "endpoint", "fixture", "fixture", "1", ticket)
    result = open_ticket("physical-1")
    assert (result < 0) == (mode == "start")
    assert registry.close_queue("physical-1") == (0 if mode == "start" else 1)
    assert trace == ["start", "quiesce", "stop"]
    if mode == "start":
        # Clean retirement despite failed startup admits a new attempt.
        assert open_ticket("physical-2") < 0
        assert registry.close_queue("physical-2") == 0
        assert trace == ["start", "quiesce", "stop"] * 2
    else:
        assert open_ticket("physical-2") < 0
        assert registry.close_queue("physical-2") == 0
        assert registry.close_queue("physical-1") == 1
        assert trace == ["start", "quiesce", "stop"]


def test_physical_queue_notification_failure_does_not_submit():
    def fail():
        raise OSError("wake failed")
    queue = NativePhysicalQueue("endpoint", fail)
    assert queue.offer(_envelope("endpoint", "request"), "actor", "text")
    _, request, target, _ = queue.take_input()
    assert queue.submit((1, request, target, (("text", "answer"),), 7, "terminal")) == -1
    assert not queue.has_output and queue.take_receipt() is None
    assert queue.close()


def test_physical_queue_cancelled_render_is_not_delivery():
    queue = NativePhysicalQueue("endpoint", lambda: None)
    assert queue.offer(_envelope("endpoint", "request"), "actor", "text")
    _, request, target, _ = queue.take_input()
    assert queue.submit((1, request, target, (("text", "answer"),), 7, "terminal")) == 0

    async def render(*_):
        raise asyncio.CancelledError()

    with pytest.raises(asyncio.CancelledError):
        asyncio.run(queue.render_one(render))
    with pytest.raises(RuntimeError, match="lane failed"):
        queue.take_receipt()
    assert not queue.close()


def test_native_endpoint_adapter_never_falls_back_to_portable_mailbox(tmp_path):
    from pal.channel.channel_endpoint_queue_base import ChannelEndpointQueueBase
    from pal.channel.native_endpoint_adapter import NativeEndpointAdapter
    from pal.channel.native_physical_provider import PhysicalBinding
    from pal.shared.agent_io import ChannelDeliveryError

    class Endpoint(ChannelEndpointQueueBase):
        def normalize_raw(self, payload):
            return dict(payload)

        def send_reply(self, response_handle, text):
            raise AssertionError("no reply")

        def inspect_health(self):
            return {}

        def inspect_auth_state(self):
            return {}

    endpoint = Endpoint(EndpointConfig("endpoint", "fixture", "private-binding"))
    observed = []

    def refuse(envelope, actor, body):
        observed.append((envelope.event.event_kind, actor, body))
        return False

    async def render(*_):
        raise AssertionError("no presentation")

    adapter = NativeEndpointAdapter(PhysicalBinding(tmp_path, "endpoint", "fixture", "fixture", "1", "one"),
                                    endpoint, refuse, lambda envelope: ("actor", envelope.event.payload["text"]), render)

    async def run():
        await adapter.start()
        assert endpoint.physical_ingress_only and endpoint.defer_control_classification
        with pytest.raises(ChannelDeliveryError) as failure:
            endpoint.accept_raw({"text": "/status"}, event_kind=EventKind.USER_MESSAGE)
        assert failure.value.reason == "native_ingress_refused"
        assert observed == [(EventKind.USER_MESSAGE, "actor", "/status")]
        assert not endpoint.mailbox.has_pending()

        # Even a pre-existing portable mailbox entry must not cause the
        # native physical adapter to silently switch business owners.
        endpoint.mailbox.put(_envelope("endpoint", "foreign"))
        with pytest.raises(ChannelDeliveryError) as failure:
            endpoint.accept_raw({"text": "new"}, event_kind=EventKind.USER_MESSAGE)
        assert failure.value.reason == "native_ingress_owner"
        assert len(observed) == 1
        endpoint.mailbox.items.clear()
        await adapter.quiesce()
        await adapter.stop()
        assert not endpoint.physical_ingress_only and not endpoint.defer_control_classification
        assert endpoint.offer_ingress is None

    asyncio.run(run())


def test_physical_queue_retains_credit_until_receipt_is_taken():
    queue = NativePhysicalQueue("endpoint", lambda: None)
    assert queue.offer(_envelope("endpoint", "request"), "actor", "text")
    _, request, target, _ = queue.take_input()
    frame = (("text", "preview"),)
    for ticket in range(1, queue.CAPACITY + 1):
        assert queue.submit((ticket, request, target, frame, 8, "preview")) == 0
    extra = (queue.CAPACITY + 1, request, target, frame, 8, "preview")
    assert queue.submit(extra) == 1

    async def render(*_):
        pass

    assert asyncio.run(queue.render_one(render))
    assert queue.submit(extra) == 1  # physical render is not a joined receipt
    assert queue.take_receipt() == (1, 0, 8)
    assert queue.submit(extra) == 0
    assert not queue.close()  # unresolved transport work is explicit


def test_physical_queue_wake_failure_after_consumption_keeps_admission():
    async def render(*_):
        pass

    def wake():
        # Simulate the provider consuming the just-appended value before
        # the failing notification returns to the Native producer.
        assert asyncio.run(queue.render_one(render))
        raise OSError("wake raced with delivery")

    queue = NativePhysicalQueue("endpoint", wake)
    assert queue.offer(_envelope("endpoint", "request"), "actor", "text")
    _, request, target, _ = queue.take_input()
    assert queue.submit((1, request, target, (("text", "answer"),), 7, "terminal")) == 0
    assert queue.take_receipt() == (1, 0, 7)
    assert queue.close()


def test_interaction_selection_requires_explicit_capability_and_human_event():
    from dataclasses import replace

    ordinary = _envelope("endpoint", "human-interaction")
    selected = replace(ordinary, event=replace(ordinary.event, event_kind=EventKind.INTERACTION_RESULT))
    body = ("interaction", "private-card", "private-token", None)
    for capable in (False, True):
        queue = NativePhysicalQueue("endpoint", lambda: None, interactive=capable)
        assert not queue.offer(ordinary, "actor", body)
        assert not queue.offer(selected, "actor", "ordinary text")
        assert not queue.offer(selected, "actor", ("interaction", "", "private-token", None))
        assert queue.offer(selected, "actor", body) is capable
        if capable:
            assert queue.take_input()[3] == body
        assert queue.close()


def test_physical_queue_keeps_normalized_image_body_detached_from_reply_target():
    queue = NativePhysicalQueue("endpoint", lambda: None)
    try:
        body = (("text", "image caption"), ("image", "data:image/png;base64,YQ==", "image/png"))
        assert queue.offer(_envelope("endpoint", "request"), "actor", body)
        assert queue.take_input() == ("actor", "request", 1, body)
        assert queue.route_snapshot("request", 1) == '{"request":"request"}'
        assert queue.route_snapshot("request", 2) is None
    finally:
        queue.close()


def test_physical_route_token_rejects_stale_duplicate_request():
    async def run():
        queue = NativePhysicalQueue("endpoint", lambda: None)
        observed = []
        try:
            envelope = _envelope("endpoint", "repeat")
            assert queue.offer(envelope, "actor", "ordinary text")
            envelope.response_handle.reply_target["request"] = "changed after admission"
            _, request, first, _ = queue.take_input()
            assert queue.route_snapshot(request, first) == '{"request":"repeat"}'
            frame = (("text", "answer"),)
            assert queue.submit((1, request, first, frame, 7, "terminal")) == 0
            # A physical queue may receive a delayed already-enqueued value. It
            # must not resolve to a successor just because request strings match.
            assert queue.submit((2, request, first, frame, 7, "preview")) == 0

            async def render(handle, frames, kind):
                observed.append((handle, frames, kind))

            assert await queue.render_one(render)
            assert queue.take_receipt() == (1, 0, 7)
            assert queue.route_snapshot(request, first) is None
            assert queue.offer(_envelope("endpoint", "repeat"), "actor", "new text")
            _, _, second, _ = queue.take_input()
            assert second > first
            assert queue.route_snapshot(request, first) is None
            assert queue.submit((3, request, first, frame, 7, "terminal")) == -1
            assert await queue.render_one(render)
            assert queue.take_receipt() == (2, 1, 0)
            assert len(observed) == 1 and observed[0][0].reply_target == {"request": "repeat"}
            assert queue.route_snapshot(request, second) == '{"request":"repeat"}'
            assert queue.submit((4, request, second, frame, 7, "terminal")) == 0
            assert await queue.render_one(render)
            assert queue.take_receipt() == (4, 0, 7)
            assert len(observed) == 2
            assert queue.close()
        finally:
            if not queue.closed:
                queue.close()

    asyncio.run(run())
