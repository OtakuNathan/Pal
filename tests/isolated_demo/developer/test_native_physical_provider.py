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


def test_selection_ack_is_scoped_one_way_and_preserves_reply():
    from dataclasses import replace

    async def scenario():
        queue = NativePhysicalQueue("endpoint", lambda: None, interactive=True, selection_ack=True)
        original = _envelope("endpoint", "click")
        selected = replace(original, event=replace(original.event, event_kind=EventKind.INTERACTION_RESULT))
        calls = []

        async def render(handle, frames, kind):
            calls.append((handle.reply_target, frames, kind))
            if kind == "selection_ack":
                raise OSError("unavailable display")

        assert queue.offer(selected, "actor", ("interaction", "card-id", "private-choice", None))
        _, request, token, _ = queue.take_input()
        assert not queue.accept_selection("wrong", token)
        assert not queue.accept_selection(request, token + 1)
        assert queue.accept_selection(request, token)
        assert not queue.accept_selection(request, token)
        assert await queue.render_one(render)
        assert calls == [({"request": "click"}, (("selection_ack", "card-id"),), "selection_ack")]
        assert queue.take_receipt() is None and queue.fence(True) == 1
        assert queue.submit((12, request, token, (("text", "failed"),), 6, "terminal")) == 0
        assert await queue.render_one(render)
        assert queue.take_receipt() == (12, 0, 6)
        assert queue.fence(True) == 0 and queue.close()

    asyncio.run(scenario())


@pytest.mark.parametrize("host,provider", [(True, True), (False, True), (True, False)])
def test_physical_selection_ack_requires_both_peers_and_preserves_reply(tmp_path, host, provider):
    from dataclasses import replace

    received = []
    ticket = "physical-1"

    class Provider:
        def __init__(self, binding, offer):
            self.binding = binding
            self.offer = offer

        async def start(self):
            assert self.binding.selection_ack is (host and provider)
            envelope = _envelope("endpoint", "click")
            selected = replace(envelope, event=replace(envelope.event, event_kind=EventKind.INTERACTION_RESULT))
            assert self.offer(selected, "actor", ("interaction", "card-7", "choice", None))

        async def render(self, handle, frames, kind):
            received.append((handle.reply_target["request"], kind, frames))

        async def quiesce(self):
            pass

        async def stop(self):
            pass

    registration = PhysicalRegistration("fixture", "1", ("fixture",), Provider, interactive=True, selection_ack=provider)
    registry = PhysicalProviderRegistry((registration,))
    fd, interactive = registry.open_queue(str(tmp_path), "endpoint", "fixture", "fixture", "1", ticket, selection_ack=host)
    try:
        assert interactive and fd >= 0
        assert registry.accepts_selection_ack(ticket) is (host and provider)
        assert os.read(fd, 1) == b"\x01"
        _, request, token, _ = registry.take_input(ticket)
        assert not received
        assert registry.accept_selection(ticket, request, token) is (host and provider)
        assert registry.fence(ticket, True) == 1
        assert registry.submit(ticket, (42, request, token, (("text", "refused"),), 7, "terminal")) == 0
        assert select.select([fd], [], [], 2)[0] == [fd]
        assert registry.take_receipt(ticket) == (42, 0, 7)
        expected = [("click", "terminal", (("text", "refused"),))]
        if host and provider:
            expected.insert(0, ("click", "selection_ack", (("selection_ack", "card-7"),)))
        assert received == expected
        assert registry.take_receipt(ticket) is None
        assert registry.fence(ticket, True) == 0
    finally:
        assert registry.close_queue(ticket) == 0


def test_model_confirmation_selection_requires_its_own_capability():
    from dataclasses import replace

    ordinary = _envelope("endpoint", "model-choice")
    selected = replace(ordinary, event=replace(ordinary.event, event_kind=EventKind.INTERACTION_RESULT))
    body = ("model_confirmation", "model-card", "private-choice", None)
    for capable in (False, True):
        queue = NativePhysicalQueue("endpoint", lambda: None, interactive=True, model_confirmation=capable)
        assert not queue.offer(ordinary, "actor", body)
        assert not queue.offer(selected, "actor", ("model_confirmation", "model-card", "private-choice", "unexpected"))
        assert queue.offer(selected, "actor", body) is capable
        if capable:
            assert queue.take_input()[3] == body
        assert queue.close()


def test_reset_confirmation_selection_requires_its_own_capability():
    from dataclasses import replace

    ordinary = _envelope("endpoint", "reset-choice")
    selected = replace(ordinary, event=replace(ordinary.event, event_kind=EventKind.INTERACTION_RESULT))
    body = ("reset_confirmation", "model-card", "private-choice", None)
    for capable in (False, True):
        queue = NativePhysicalQueue("endpoint", lambda: None, interactive=True, reset_confirmation=capable)
        assert not queue.offer(ordinary, "actor", body)
        assert not queue.offer(selected, "actor", ("reset_confirmation", "model-card", "private-choice", "unexpected"))
        assert queue.offer(selected, "actor", body) is capable
        if capable:
            assert queue.take_input()[3] == body
        assert queue.close()


def test_model_menu_selection_requires_its_own_capability():
    from dataclasses import replace

    ordinary = _envelope("endpoint", "menu-choice")
    selected = replace(ordinary, event=replace(ordinary.event, event_kind=EventKind.INTERACTION_RESULT))
    body = ("model_menu", "model-card", "private-choice", None)
    for capable in (False, True):
        queue = NativePhysicalQueue("endpoint", lambda: None, interactive=True, model_menu=capable)
        assert not queue.offer(ordinary, "actor", body)
        assert not queue.offer(selected, "actor", ("model_menu", "model-card", "private-choice", "unexpected"))
        assert queue.offer(selected, "actor", body) is capable
        if capable:
            assert queue.take_input()[3] == body
        assert queue.close()


def test_control_panel_selection_requires_exact_capability_and_human_event():
    from dataclasses import replace

    ordinary = _envelope("endpoint", "panel-choice")
    selected = replace(ordinary, event=replace(ordinary.event, event_kind=EventKind.INTERACTION_RESULT))
    body = ("control_panel", "panel-card", "private-choice", None)
    for capable in (False, True):
        # A model menu capability does not implicitly grant panel selection.
        queue = NativePhysicalQueue("endpoint", lambda: None, interactive=True,
                                    model_menu=True, control_panel=capable)
        assert not queue.offer(ordinary, "actor", body)
        assert not queue.offer(selected, "actor", ("control_panel", "panel-card", "private-choice", "/status"))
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
            borrowed = queue.echo_target(first)
            assert borrowed.reply_target == {"request": "repeat"}
            borrowed.reply_target.clear()
            assert queue.echo_target(first).reply_target == {"request": "repeat"}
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
            assert queue.echo_target(first) is None and queue.echo_target(second) is not None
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


@pytest.mark.parametrize("enabled", [True, False])
def test_fixed_sleep_notice_uses_only_exact_observed_physical_handle(enabled):
    from pal.channel.native_physical_queue import SLEEP_NOTICE_EXTENT, SLEEP_NOTICE_TEXT
    from pal.memory.generation_maintenance import BACKEND_SLEEP_NOTICE

    assert SLEEP_NOTICE_TEXT == BACKEND_SLEEP_NOTICE

    async def run():
        queue = NativePhysicalQueue("endpoint", lambda: None, sleep_notice=enabled)
        received = []
        async def render(handle, frames, kind):
            received.append((handle.reply_target.copy(), frames, kind))
            handle.reply_target["request"] = "provider mutated"
        try:
            assert queue.offer(_envelope("endpoint", "selected"), "actor", "text")
            _, request, token, _ = queue.take_input()
            assert queue.submit_sleep_notice(1, request, '{"request":"selected"}') == -1
            target = queue.route_snapshot(request, token, True)
            assert target is not None
            assert queue.submit_sleep_notice(1, "unselected", target) == -1
            assert queue.submit_sleep_notice(1, request, "{}") == -1
            # Ordinary presentation may never pass arbitrary maintenance content.
            assert queue.submit((1, request, token, (("text", "arbitrary"),), 9, "maintenance")) == -1
            assert queue.submit((1, request, token, (("text", "answer"),), 6, "terminal")) == 0
            assert await queue.render_one(render)
            assert queue.take_receipt() == (1, 0, 6)
            assert queue.route_snapshot(request, token) is None
            # Buffered ingress does not select or revoke the persisted route.
            assert queue.offer(_envelope("endpoint", "buffered"), "actor", "new text")
            assert queue.submit_sleep_notice(2, request, target) == (0 if enabled else -1)
            if enabled:
                assert await queue.render_one(render)
                assert queue.take_receipt() == (2, 0, SLEEP_NOTICE_EXTENT)
                assert received[-1] == ({"request": "selected"}, (("text", SLEEP_NOTICE_TEXT),), "maintenance")
                assert queue.submit_sleep_notice(3, request, target) == 0
                _, next_request, next_token, _ = queue.take_input()
                assert queue.route_snapshot(next_request, next_token) is not None
                # Auxiliary route inspection must not replace the selected notice route.
                assert queue.submit_sleep_notice(4, request, target) == 0
                assert queue.route_snapshot(next_request, next_token, True) is not None
                # A stale admitted ticket must not render to a newer snapshot.
                assert await queue.render_one(render)
                assert queue.take_receipt() == (3, 1, 0)
                assert queue.submit_sleep_notice(5, request, target) == -1
                assert await queue.render_one(render)
                assert queue.take_receipt() == (4, 1, 0)
                assert len(received) == 2
            assert queue.close()
        finally:
            if not queue.closed:
                queue.close()

    asyncio.run(run())


def test_fixed_sleep_notice_physical_receipt_and_mount_retirement(tmp_path):
    from pal.channel.native_physical_queue import SLEEP_NOTICE_EXTENT, SLEEP_NOTICE_TEXT
    entered, release = threading.Event(), threading.Event()
    calls = []

    class Provider:
        def __init__(self, binding, offer):
            self.binding = binding
            self.offer = offer

        async def start(self):
            assert self.offer(_envelope("endpoint", "selected"), "actor", "text")

        async def render(self, handle, frames, kind):
            calls.append((handle.reply_target, frames, kind))
            if kind == "maintenance":
                entered.set()
                await asyncio.to_thread(release.wait, 2)
                if len(calls) == 3:
                    raise OSError("physical failure")

        async def quiesce(self):
            pass

        async def stop(self):
            pass

    registry = PhysicalProviderRegistry((PhysicalRegistration("fixture", "1", ("fixture",), Provider, sleep_notice=True),))
    def open_ticket(ticket):
        return registry.open_queue(str(tmp_path), "endpoint", "fixture", "fixture", "1", ticket)

    mount = "physical-1"
    opened = open_ticket(mount)
    assert isinstance(opened, tuple) and opened[1:] == (False, True)
    fd = opened[0]
    assert fd >= 0
    try:
        _, request, token, _ = registry.take_input(mount)
        target = registry.route_snapshot(mount, (request, token, True))
        assert target is not None
        os.read(fd, 1)
        assert registry.submit(mount, (1, request, token, (("text", "answer"),), 6, "terminal")) == 0
        assert select.select([fd], [], [], 2)[0] == [fd]
        assert registry.take_receipt(mount) == (1, 0, 6)
        os.read(fd, 1)
        assert registry.submit_sleep_notice("physical-2", (2, request, target)) == -1
        assert registry.submit_sleep_notice(mount, (2, request, target)) == 0
        assert entered.wait(2)
        assert registry.take_receipt(mount) is None
        release.set()
        assert select.select([fd], [], [], 2)[0] == [fd]
        assert registry.take_receipt(mount) == (2, 0, SLEEP_NOTICE_EXTENT)
        os.read(fd, 1)
        assert registry.submit_sleep_notice(mount, (3, request, target)) == 0
        assert select.select([fd], [], [], 2)[0] == [fd]
        assert registry.take_receipt(mount) == (3, 1, 0)
        assert calls[-1] == ({"request": "selected"}, (("text", SLEEP_NOTICE_TEXT),), "maintenance")
    finally:
        release.set()
        assert registry.close_queue(mount) == 0

    successor = "physical-2"
    opened = open_ticket(successor)
    assert isinstance(opened, tuple) and opened[0] >= 0
    try:
        assert registry.submit_sleep_notice(mount, (4, request, target)) == -1
        assert registry.submit_sleep_notice(successor, (4, request, target)) == -1
    finally:
        assert registry.close_queue(successor) == 0


@pytest.mark.parametrize("timeout", [float("nan"), float("inf"), -1, 0, 121, True])
def test_physical_registration_rejects_invalid_lifecycle_interval(timeout):
    with pytest.raises(ValueError, match="conflicting physical provider registration"):
        PhysicalProviderRegistry((PhysicalRegistration("fixture", "1", ("fixture",), lambda *_: None, lifecycle_seconds=timeout),))


def test_ack_consumes_only_the_selected_cache_route():
    from dataclasses import replace

    async def scenario():
        queue = NativePhysicalQueue("endpoint", lambda: None, interactive=True, cache_notice=True, selection_ack=True)
        shown = ("show", "cache_warm_one", "compact", "dismiss", "disable", 50000, 60, "none")
        rendered = []

        async def render(handle, frames, kind):
            rendered.append(kind)

        assert queue.offer(_envelope("endpoint", "original"), "actor", "hello")
        _, request, token, _ = queue.take_input()
        target = queue.route_snapshot(request, token, True)
        assert queue.submit((1, request, token, (("text", "hello"),), 5, "terminal")) == 0
        assert await queue.render_one(render) and queue.take_receipt() == (1, 0, 5)
        assert queue.submit_cache_notice(2, request, target, shown) == 0
        assert await queue.render_one(render) and queue.take_receipt() == (2, 0, 1)
        for ticket, actor, choice in ((3, "other", "dismiss"), (4, "actor", "invalid"), (5, "actor", "dismiss")):
            click = _envelope("endpoint", f"click-{ticket}")
            event = replace(click.event, event_kind=EventKind.INTERACTION_RESULT)
            assert queue.offer(replace(click, event=event), actor, ("cache_notice", shown[1], choice, None))
            _, key, route, _ = queue.take_input()
            assert queue.accept_selection(key, route) is (ticket == 5)
            if ticket == 5:
                assert await queue.render_one(render) and queue.take_receipt() is None
            assert queue.submit((ticket, key, route, (("text", "result"),), 6, "terminal")) == 0
            assert await queue.render_one(render) and queue.take_receipt() == (ticket, 0, 6)
            assert queue.fence(True) == (0 if ticket == 5 else 1)
        assert rendered.count("selection_ack") == 1
        assert queue.close()

    asyncio.run(scenario())


def test_fixed_cache_notice_retains_original_route_and_exact_withdrawal():
    from pal.channel.native_physical_queue import NativePhysicalQueue

    show = ("show", "cache_warm_first", "compact-token", "dismiss-token", "disable-token", 50000, 60, "none")
    stale = ("show", "cache_warm_stale", "compact-token", "dismiss-token", "disable-token", 50000, 60, "none")

    async def scenario():
        calls = []

        async def render(handle, frames, kind):
            calls.append((handle.reply_target, frames, kind))

        queue = NativePhysicalQueue("endpoint", lambda: None, interactive=True, cache_notice=True)
        try:
            assert queue.offer(_envelope("endpoint", "first"), "actor", "first")
            _, request, token, _ = queue.take_input()
            first = queue.route_snapshot(request, token, True)
            assert first is not None
            assert queue.submit((1, request, token, (("text", "first"),), 5, "terminal")) == 0
            assert await queue.render_one(render)
            assert queue.take_receipt() == (1, 0, 5)
            assert queue.submit_cache_notice(2, request, first, ("result", "cache_warm_hot", "compacted", None, False)) == -1
            assert queue.submit_cache_notice(2, request, first, show) == 0
            assert queue.submit_cache_notice(3, request, first, show) == -1
            assert await queue.render_one(render)
            assert queue.take_receipt() == (2, 0, 1)
            assert calls[-1] == ({"request": "first"},
                                 (("cache_notice", "cache_warm_first", "compact-token", "dismiss-token", "disable-token",
                                   "50000", "60", "none"),), "cache_notice")
            assert queue.submit_cache_notice(3, request, first, stale) == 0
            assert queue.offer(_envelope("endpoint", "second"), "actor", "second")
            _, next_request, next_token, _ = queue.take_input()
            second = queue.route_snapshot(next_request, next_token, True)
            assert second and second != first
            assert await queue.render_one(render)  # stale before physical show
            assert queue.take_receipt() == (3, 1, 0)
            assert queue.submit_cache_notice(4, next_request, second, ("withdraw", "cache_warm_first")) == -1
            assert queue.submit_cache_notice(4, request, first, ("withdraw", "cache_warm_first")) == 0
            assert queue.submit_cache_notice(5, request, first, ("withdraw", "cache_warm_first")) == -1
            assert await queue.render_one(render)
            assert queue.take_receipt() == (4, 0, 1)
            assert calls[-1] == ({"request": "first"}, (("cache_notice_withdraw", "cache_warm_first"),), "cache_notice_withdraw")
            assert queue.submit_cache_notice(5, request, first, ("withdraw", "cache_warm_stale")) == 0
            count = len(calls)
            assert await queue.render_one(render) and queue.take_receipt() == (5, 0, 1)
            assert len(calls) == count  # exact proof that the stale show never started
            assert queue.submit((6, next_request, next_token, (("text", "second"),), 6, "terminal")) == 0
            assert await queue.render_one(render) and queue.take_receipt() == (6, 0, 6)
            assert queue.close()
        finally:
            if not queue.closed:
                queue.close()

    asyncio.run(scenario())


def test_fixed_hot_compact_result_never_replays_to_replacement_route():
    result = ("result", "cache_warm_hot", "compacted", None, False)

    async def scenario():
        calls = []
        async def render(handle, frames, kind):
            calls.append((handle.reply_target, frames, kind))

        queue = NativePhysicalQueue("endpoint", lambda: None, interactive=True, cache_notice=True, cache_hot_result=True)
        async def ordinary(request_id, ticket):
            assert queue.offer(_envelope("endpoint", request_id), "actor", "question")
            _, request, token, _ = queue.take_input()
            target = queue.route_snapshot(request, token, True)
            assert queue.submit((ticket, request, token, (("complete", "generation", "stop"),), 0, "terminal")) == 0
            assert await queue.render_one(render) and queue.take_receipt() == (ticket, 0, 0)
            return request, target

        try:
            first, target = await ordinary("first", 1)
            assert queue.submit_cache_notice(2, first, target, ("result", "cache_warm_hot", "failed", "{}", False)) == -1
            assert queue.submit_cache_notice(2, first, target, result) == 0
            assert queue.submit_cache_notice(3, first, target, result) == -1
            assert await queue.render_one(render) and queue.take_receipt() == (2, 0, 1)
            assert calls[-1] == ({"request": "first"}, (("cache_hot_result", "cache_warm_hot", "compacted", "", "0"),),
                                 "cache_hot_result")
            assert queue.submit_cache_notice(3, first, target, result) == -1
            second, target2 = await ordinary("second", 3)
            assert queue.submit_cache_notice(4, first, target, result) == -1
            assert queue.submit_cache_notice(4, second, target2, result) == 0
            # Replace the remembered route before the physical send.
            assert queue.offer(_envelope("endpoint", "third"), "actor", "question")
            _, third, token, _ = queue.take_input()
            assert queue.route_snapshot(third, token, True)
            count = len(calls)
            assert await queue.render_one(render) and queue.take_receipt() == (4, 1, 0)
            assert len(calls) == count
            assert queue.submit((5, third, token, (("complete", "generation", "stop"),), 0, "terminal")) == 0
            assert await queue.render_one(render) and queue.take_receipt() == (5, 0, 0)
            assert queue.close()
        finally:
            if not queue.closed:
                queue.close()

    asyncio.run(scenario())


def test_physical_provider_command_menu_is_exact_detached_mount_data(tmp_path):
    observed = []

    class Provider:
        def __init__(self, binding, offer):
            observed.append(binding.command_menu)

        async def start(self):
            pass

        async def quiesce(self):
            pass

        async def stop(self):
            pass

    registry = PhysicalProviderRegistry((PhysicalRegistration("fixture", "1", ("fixture",), Provider),))
    menu = (("control", "Human control help"), ("status", "Status"))
    for i, bad in enumerate((
        (("control", "a"), ("control", "b")), (("not/command", "a"),),
        (("status", ""),), (("status", "bad\0description"),),
    ), 1):
        ticket = f"physical-{i}"
        assert registry.open_queue(str(tmp_path), "endpoint", "fixture", "fixture", "1", ticket, bad) < 0
        assert registry.close_queue(ticket) == 0
    assert observed == []
    assert registry.open_queue(str(tmp_path), "endpoint", "fixture", "fixture", "1", "physical-5", menu) >= 0
    assert observed == [menu]
    assert registry.auth_fields("physical-5") == ()
    assert registry.close_queue("physical-5") == 0


def test_default_task_destination_is_detached_on_provider_lane(tmp_path):
    trace = []

    class Provider:
        def __init__(self, binding, offer):
            self.ticket = binding.ticket

        async def start(self):
            trace.append(("start", threading.get_ident()))

        async def quiesce(self):
            trace.append(("quiesce", threading.get_ident()))

        async def stop(self):
            trace.append(("stop", threading.get_ident()))

    def destination(provider):
        trace.append(("snapshot", threading.get_ident()))
        return targets[provider.ticket]

    targets = {"physical-1": ("scope", '{"key":"private"}'), "physical-2": None,
               "physical-3": ("bad\0scope", "{}"), "physical-4": ("scope", "界" * 22000)}
    with pytest.raises(ValueError):
        PhysicalProviderRegistry((PhysicalRegistration("fixture", "1", ("fixture",), Provider, task_destination=destination),))
    registry = PhysicalProviderRegistry((PhysicalRegistration(
        "fixture", "1", ("fixture",), Provider, task_notice=True, task_destination=destination,
    ),))
    for ticket, expected in targets.items():
        trace.clear()
        opened = registry.open_queue(str(tmp_path), "endpoint", "fixture", "fixture", "1", ticket)
        try:
            if ticket == "physical-1":
                assert len(opened) == 11 and opened[-1] == expected
            elif ticket == "physical-2":
                assert len(opened) == 10 and opened[-1] is True
            else:
                assert opened == -1
        finally:
            assert registry.close_queue(ticket) == 0
        assert [event for event, _ in trace] == ["start", "snapshot", "quiesce", "stop"]
        assert len({owner for _, owner in trace}) == 1 and trace[0][1] != threading.get_ident()


def test_failed_provider_has_no_auth_contract(tmp_path):
    def refuse(binding, offer):
        raise ValueError("fixture refusal")

    registration = PhysicalRegistration("fixture", "1", ("fixture",), refuse, auth_fields=("token",))
    registry = PhysicalProviderRegistry((registration,))
    ticket = "physical-1"
    try:
        assert registry.open_queue(str(tmp_path), "endpoint", "fixture", "fixture", "1", ticket) == -1
        assert registry.auth_fields(ticket) is None
    finally:
        assert registry.close_queue(ticket) == 0


@pytest.mark.parametrize("fields", [["key"], ("",), (123,), ("key", "key"), ("auth_keys",), ("paired",), ("x.y",)])
def test_provider_rejects_invalid_auth_fields(fields):
    with pytest.raises(ValueError, match="conflicting physical provider registration"):
        PhysicalProviderRegistry((PhysicalRegistration("fixture", "1", ("fixture",), lambda binding, offer: None, auth_fields=fields),))


def test_installed_channel_generation_retains_inflight_reply(tmp_path, monkeypatch):
    import py_compile
    import sys
    from types import SimpleNamespace

    from pal.channel import native_installed_provider as adapter

    monkeypatch.setattr(adapter, "_last_ticket", 0)
    folder = tmp_path / "channel/providers/fixture"
    folder.mkdir(parents=True)
    (folder / "provider.toml").write_text('''provider_id = "fixture"
version = "1"
[native_physical]
module = "pal.channel.native_installed_provider"
endpoint_types = ["fixture"]
''')
    trace = []
    started, release = threading.Event(), threading.Event()
    monkeypatch.setitem(sys.modules, "_channel_trace", SimpleNamespace(
        trace=trace, started=started, release=release, envelope=_envelope,
    ))
    contribution = folder / "native_physical.py"
    helper = folder / "helper.py"
    contribution.write_text('''import asyncio
import _channel_trace as log
from pal.channel.native_physical_provider import PhysicalRegistration
from .helper import revision

class Provider:
    def __init__(self, binding, offer):
        self.binding, self.offer = binding, offer

    async def start(self):
        log.trace.append(("start", revision, self.binding.ticket))
        assert self.offer(log.envelope(self.binding.endpoint, "same"), "actor", "hello")

    async def render(self, handle, frames, kind):
        log.started.set()
        while not log.release.is_set():
            await asyncio.sleep(0.001)
        log.trace.append(("render", revision, self.binding.ticket))

    async def quiesce(self):
        pass

    async def stop(self):
        log.trace.append(("stop", revision, self.binding.ticket))

def native_registration():
    if revision == "bad":
        raise ValueError("invalid candidate")
    return PhysicalRegistration("fixture", "1", ("fixture",), Provider, auth_fields=(revision,))
''')
    helper.write_text('revision = "old"\n')
    stamp = helper.stat().st_mtime_ns
    py_compile.compile(str(helper), doraise=True, invalidation_mode=py_compile.PycInvalidationMode.TIMESTAMP)

    def edit(tag):
        helper.write_text(f'revision = "{tag}"\n')
        os.utime(helper, ns=(stamp, stamp))

    def mount(number, generation, endpoint="one"):
        return adapter.open_channel_generation(str(tmp_path), endpoint, "fixture", "fixture", "1",
                                               f"physical-{number}", (), f"physical-{generation}")

    def namespaces():
        return {name for name in sys.modules if name.startswith("_pal_native_channel_package_")}

    original, original_hooks = namespaces(), list(sys.meta_path)
    first, successor = "physical-1", "physical-4"
    try:
        fd = mount(1, 1)
        assert fd >= 0
        old = namespaces() - original
        assert old
        _, request, token, _ = adapter.take_input(first)
        assert os.read(fd, 1) == b"\x01"
        frame = (1, request, token, (("text", "answer"), ("complete", "generation", "stop")), 8, "terminal")
        assert adapter.submit(first, frame) == 0 and started.wait(2)
        assert adapter.release_channel_generation(first) == 1
        edit("bad")
        assert mount(2, 2, "other") == -1
        assert adapter.close_queue("physical-2") == adapter.release_channel_generation("physical-2") == 0
        assert namespaces() == original | old
        edit("new")
        assert mount(3, 1, "other") >= 0
        assert adapter.channel_auth_fields("physical-2") == ""
        assert adapter.channel_auth_fields("physical-3") == '["old"]'
        assert trace[-1] == ("start", "old", "physical-3")
        assert adapter.take_input("physical-3")[1] == "same"
        assert adapter.close_queue("physical-3") == 0
        assert mount(4, 4, "other") >= 0
        assert adapter.channel_auth_fields("physical-3") == ""
        assert adapter.channel_auth_fields(first) == '["old"]'
        assert adapter.channel_auth_fields(successor) == '["new"]'
        assert trace[-1] == ("start", "new", successor)
        assert adapter.release_channel_generation(first) == 1
        release.set()
        assert select.select([fd], [], [], 2)[0] == [fd]
        assert adapter.take_receipt(first) == (1, 0, 8)
        assert trace[-1] == ("render", "old", first)
        assert adapter.take_receipt(successor) is None
        assert adapter.close_queue(first) == adapter.release_channel_generation(first) == 0
        assert not old.intersection(namespaces())
        assert adapter.submit(first, frame) == -1
        assert adapter.close_queue(first) == adapter.release_channel_generation(first) == 0
        assert mount(5, 1) == -1
        assert adapter.take_input(successor)[1] == "same"
        assert adapter.close_queue(successor) == adapter.release_channel_generation(successor) == 0
        assert namespaces() == original and sys.meta_path == original_hooks
    finally:
        release.set()
        for i in range(1, 6):
            adapter.close_queue(f"physical-{i}")
        for i in range(1, 6):
            adapter.release_channel_generation(f"physical-{i}")


def test_live_withdrawal_fence_observes_accepted_input_and_receipt():
    queue = NativePhysicalQueue("endpoint", lambda: None)
    try:
        assert queue.fence(True) == 0
        assert not queue.offer(_envelope("endpoint", "request"), "actor", "text")
        assert queue.fence(False) == 0
        assert queue.offer(_envelope("endpoint", "request"), "actor", "text")
        assert queue.fence(True) == 1
        _, request, target, _ = queue.take_input()
        assert queue.fence(True) == 1
        frames = (("text", "answer"), ("complete", "generation", "stop"))
        assert queue.submit((1, request, target, frames, 8, "terminal")) == 0

        async def render(*_):
            assert queue.fence(True) == 1

        assert asyncio.run(queue.render_one(render))
        assert queue.fence(True) == 1
        assert queue.take_receipt() == (1, 0, 8)
        assert queue.fence(True) == 0
    finally:
        assert queue.close()
    assert queue.fence(True) == -1


def test_physical_render_deadline_includes_backlog_and_preserves_next_turn():
    queue = NativePhysicalQueue("endpoint", lambda: None)
    queue.DELIVERY_SECONDS = .05
    calls = []

    def admit(ticket):
        assert queue.offer(_envelope("endpoint", str(ticket)), "actor", "text")
        _, request, token, _ = queue.take_input()
        assert queue.submit((ticket, request, token, (("text", "reply"),), 6, "terminal")) == 0

    async def render(handle, frames, kind):
        calls.append(kind)
        if len(calls) == 1:
            await asyncio.sleep(10)

    async def exercise():
        admit(1)
        admit(2)
        assert await queue.render_one(render)
        assert queue.take_receipt() == (1, 1, 0)
        assert await queue.render_one(render)
        assert queue.take_receipt() == (2, 1, 0)
        assert calls == ["terminal"]
        admit(3)
        assert await queue.render_one(render)
        assert queue.take_receipt() == (3, 0, 6)
        assert calls == ["terminal", "terminal"]

    asyncio.run(exercise())
    assert queue.close()
