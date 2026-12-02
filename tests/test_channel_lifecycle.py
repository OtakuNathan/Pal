from __future__ import annotations

import asyncio
from pathlib import Path

import pytest

from pal.channel.formal import render_endpoint_hub_implementation_relation
from pal.channel.capabilities import ChannelIntrospectionProvider
from pal.channel.channel_endpoint_queue_base import ChannelEndpointQueueBase
from pal.channel.contracts import EndpointConfig, QueuedReply, ResponseHandle
from pal.channel.lifecycle import (
    ABSENT_ENDPOINT_HUB_SNAPSHOT,
    EndpointHubAction,
    EndpointHubInvariantError,
    EndpointHubSnapshot,
    EndpointHubState,
    iter_endpoint_hub_reducer_edges,
    reduce_endpoint_hub,
)
from pal.channel.runtime import ChannelEndpointHub, ChannelRuntime


class _FailingStartEndpoint(ChannelEndpointQueueBase):
    def normalize_raw(self, payload):
        return dict(payload or {})

    def send_reply(self, response_handle: ResponseHandle, text: str) -> None:
        _ = response_handle, text

    def inspect_health(self) -> dict[str, object]:
        return {"healthy": False}

    def inspect_auth_state(self) -> dict[str, object]:
        return {"authorized": False}

    async def start_async(self) -> None:
        raise RuntimeError("startup failed")


class _Endpoint(ChannelEndpointQueueBase):
    def normalize_raw(self, payload):
        return dict(payload or {})

    def send_reply(self, response_handle: ResponseHandle, text: str) -> None:
        _ = response_handle, text

    def inspect_health(self) -> dict[str, object]:
        return {"healthy": True}

    def inspect_auth_state(self) -> dict[str, object]:
        return {"authorized": True}


def _endpoint(endpoint_id: str) -> _Endpoint:
    return _Endpoint(
        endpoint=EndpointConfig(
            endpoint_id=endpoint_id,
            channel_kind="demo",
            binding_key=f"demo:{endpoint_id}",
        )
    )


def test_generated_endpoint_hub_relation_matches_runtime_reducer() -> None:
    generated = Path("spec/channel/EndpointHubImplementationReducer.tla").read_text(
        encoding="utf-8"
    )
    assert generated == render_endpoint_hub_implementation_relation()


@pytest.mark.parametrize(
    ("source", "buffer_empty", "action", "target"),
    iter_endpoint_hub_reducer_edges(),
)
def test_runtime_hub_applies_every_generated_reducer_edge(
    source: EndpointHubSnapshot,
    buffer_empty: bool,
    action: EndpointHubAction,
    target: EndpointHubSnapshot,
) -> None:
    hub = ChannelEndpointHub(
        endpoint_id="edge",
        state=source.state,
        physical_present=source.physical_present,
        transport_present=source.transport_present,
        published=source.published,
        publish_when_ready=source.publish_when_ready,
    )
    if not buffer_empty:
        hub.buffer.append(object())  # reducer observes only whether backlog exists

    assert hub.apply(action) == target
    assert hub.snapshot == target


def test_missing_endpoint_lifecycle_does_not_fall_back_to_recovery_socket() -> None:
    runtime = ChannelRuntime()
    recovery = runtime.ensure_endpoint_hub(
        "socket_recovery",
        provider_id="socket",
        channel_kind="socket",
    )
    runtime.set_recovery_endpoint("socket_recovery")
    before = (
        recovery.state,
        recovery.provider_id,
        recovery.transition_epoch,
        recovery.published,
    )

    with pytest.raises(EndpointHubInvariantError, match="outside the physical lifecycle"):
        runtime.begin_endpoint_transition("physically_missing", provider_id="removed")

    assert runtime.get_endpoint_hub("physically_missing") is None
    assert (
        recovery.state,
        recovery.provider_id,
        recovery.transition_epoch,
        recovery.published,
    ) == before


def test_physical_removal_requires_registered_recovery_hub() -> None:
    runtime = ChannelRuntime()
    hub = runtime.ensure_endpoint_hub("origin", provider_id="demo")

    with pytest.raises(EndpointHubInvariantError, match="without a recovery endpoint"):
        runtime.remove_endpoint_hub("origin")

    assert runtime.get_endpoint_hub("origin") is hub
    assert hub.state == EndpointHubState.DISCOVERED


def test_missing_state_has_no_lifecycle_transition() -> None:
    with pytest.raises(EndpointHubInvariantError, match="illegal endpoint hub transition"):
        reduce_endpoint_hub(
            ABSENT_ENDPOINT_HUB_SNAPSHOT,
            EndpointHubAction.BEGIN_TRANSITION,
            buffer_empty=True,
        )


def test_first_transport_start_failure_leaves_discovered_hub_degraded() -> None:
    asyncio.run(_assert_first_transport_start_failure_leaves_hub_degraded())


async def _assert_first_transport_start_failure_leaves_hub_degraded() -> None:
    runtime = ChannelRuntime()
    hub = runtime.ensure_endpoint_hub(
        "new_endpoint",
        provider_id="demo",
        channel_kind="demo",
    )
    await runtime.start_async()
    endpoint = _FailingStartEndpoint(
        endpoint=EndpointConfig(
            endpoint_id="new_endpoint",
            channel_kind="demo",
            binding_key="demo:1",
        )
    )

    with pytest.raises(RuntimeError, match="startup failed"):
        await runtime.replace_endpoint_async(endpoint)

    assert runtime.get_endpoint("new_endpoint") is None
    assert hub.state == EndpointHubState.DEGRADED
    assert not hub.published


def test_runtime_owned_replace_restores_prior_publication_after_drain() -> None:
    runtime = ChannelRuntime()
    runtime.register_endpoint(_endpoint("origin"))
    assert runtime.publish_endpoint("origin")

    runtime.replace_endpoint(_endpoint("origin"))

    hub = runtime.get_endpoint_hub("origin")
    assert hub is not None
    assert hub.state == EndpointHubState.ATTACHED
    assert hub.transport_present
    assert hub.published
    assert hub.publish_when_ready


def test_direct_register_cannot_publish_until_existing_backlog_drains() -> None:
    runtime = ChannelRuntime()
    hub = runtime.ensure_endpoint_hub("origin", provider_id="demo")
    endpoint = _endpoint("origin")
    endpoint.disable()
    item = QueuedReply(
        reply_id="buffered",
        response_handle=ResponseHandle(endpoint_id="origin"),
        endpoint=endpoint.endpoint,
        text="survive attach",
    )
    hub.append("reply", item.reply_id, item)

    runtime.register_endpoint(endpoint)
    assert hub.state == EndpointHubState.DRAINING
    assert not runtime.publish_endpoint("origin")
    assert not hub.published
    assert hub.publish_when_ready

    endpoint.enable()
    runtime.sync_endpoints()
    assert hub.state == EndpointHubState.ATTACHED
    assert not hub.buffer
    assert hub.published


def test_transport_removal_withdraws_capability_in_same_reducer_step() -> None:
    runtime = ChannelRuntime()
    runtime.register_endpoint(_endpoint("origin"))
    assert runtime.publish_endpoint("origin")

    assert runtime.remove_endpoint("origin")

    hub = runtime.get_endpoint_hub("origin")
    assert hub is not None
    assert hub.state == EndpointHubState.DETACHED
    assert not hub.transport_present
    assert not hub.published
    assert not hub.publish_when_ready
    assert runtime.list_endpoint_hubs(published_only=True) == ()


def test_visibility_projection_failure_cannot_half_apply_lifecycle_state() -> None:
    runtime = ChannelRuntime()
    runtime.register_endpoint(_endpoint("origin"))
    callback_count = 0

    def _project_visibility() -> None:
        nonlocal callback_count
        callback_count += 1
        if callback_count == 2:
            raise RuntimeError("projection failed")

    runtime.on_hub_visibility_changed = _project_visibility
    assert runtime.publish_endpoint("origin")

    with pytest.raises(RuntimeError, match="projection failed"):
        runtime.begin_endpoint_transition("origin")

    hub = runtime.get_endpoint_hub("origin")
    assert hub is not None
    assert hub.state == EndpointHubState.ATTACHED
    assert hub.published
    assert hub.publish_when_ready
    assert hub.transition_epoch == 1

    runtime.fail_endpoint_transition("origin", "original failure")
    assert hub.state == EndpointHubState.ATTACHED
    assert hub.published
    assert hub.last_error == "original failure"


def test_capability_republication_swaps_registry_generation_without_unmount_gap(monkeypatch) -> None:
    from pal.channel import register_with_core
    from tests.core_factory import build_core

    core = build_core()
    handle = register_with_core(core.context, ChannelRuntime())
    core.publish_module_capabilities("channel")
    runtime = core.context.execution_runtime
    previous = handle.mounted_subtree
    generation = runtime.registry_generation
    def reject_unmount(_handle):
        raise AssertionError("republish must not expose an empty registry generation")
    monkeypatch.setattr(runtime.implementation, "unmount_subtree", reject_unmount)
    try:
        published = handle.introspection_provider._republish_capabilities()
        assert published == handle.published_capabilities
        assert runtime.registry_generation is not generation
        replacement = handle.mounted_subtree
        assert replacement is not previous and replacement.mounted
        assert runtime.registry_generation.mounted_subtrees["channel"].admission is replacement.admission
        assert replacement.admission.live
        assert not previous.mounted and not previous.admission.live
    finally:
        core.close()
        runtime.shutdown()


def test_failed_skill_projection_refresh_restores_callable_channel(monkeypatch) -> None:
    from pal.channel import register_with_core
    from pal.execution.contracts import CapabilityCall
    from pal.skill.capabilities import register_with_core as register_skill
    from pal.skill.repository import ReadOnlySkillRepository
    from pal.skill.service import SkillService
    from tests.core_factory import build_core

    core = build_core()
    repository = ReadOnlySkillRepository()
    register_skill(core.context, SkillService(repository=repository))
    handle = register_with_core(core.context, ChannelRuntime())
    core.publish_module_capabilities("channel")
    runtime = core.context.execution_runtime
    previous = handle.mounted_subtree
    old_names = set(handle.published_capabilities)
    delete = repository.delete_declared_skills_for_module
    attempts = 0
    def fail_once(module_id):
        nonlocal attempts
        attempts += 1
        if attempts == 1:
            raise OSError("transient skill storage error")
        return delete(module_id)
    monkeypatch.setattr(repository, "delete_declared_skills_for_module", fail_once)
    try:
        with pytest.raises(OSError, match="transient skill storage error"):
            handle.introspection_provider._republish_capabilities()
        restored = handle.mounted_subtree
        assert restored is not previous and restored.mounted
        assert restored.admission.live and not previous.admission.live
        assert runtime.registry_generation.mounted_subtrees["channel"].admission is restored.admission
        assert set(handle.published_capabilities) == old_names
        result = runtime.call_registered(CapabilityCall(name="list_channel_endpoints", args={}))
        assert result.status == "ok", result
        core.publish_module_capabilities("channel")
        assert "channel" in runtime.registry_generation.mounted_subtrees
        assert core.context.module_publications.handles["channel"] is handle
    finally:
        core.close()
        runtime.shutdown()


def test_direct_ingress_retains_compiled_fifo_under_backpressure() -> None:
    from pal.channel.ingress import ChannelIngressCompiler
    from pal.shared import EventKind

    runtime = ChannelRuntime(ingress_compiler=ChannelIngressCompiler())
    endpoint = _endpoint("origin")
    runtime.register_endpoint(endpoint)
    receipts = []

    def offer(event):
        receipts.append(event)
        return len(receipts) != 2

    runtime.bind_ingress(offer)
    for text in ("first", "full", "after full"):
        endpoint.accept_raw({"text": text}, event_kind=EventKind.USER_MESSAGE)
    assert not endpoint.has_pending()
    queued = runtime.mailbox.drain()
    assert queued[0] is receipts[1]
    assert [event.payload.event.payload.text for event in [receipts[0], *queued]] == ["first", "full", "after full"]
    assert len(receipts) == 2
    assert all(event.payload.opening_delivery_binding.endpoint.endpoint_id == "origin" for event in queued)


def test_direct_user_ingress_wraps_only_source_queue_entries(monkeypatch) -> None:
    from pal.channel.ingress import ChannelIngressCompiler
    from pal.shared import EventKind

    runtime = ChannelRuntime(ingress_compiler=ChannelIngressCompiler())
    endpoint = _endpoint("origin")
    runtime.register_endpoint(endpoint)
    compiled, wrapped = [], []
    wrap = runtime._source_event

    def offer_user(envelope):
        compiled.append(envelope)
        return len(compiled) == 1

    def source_event(envelope):
        wrapped.append(envelope)
        return wrap(envelope)

    monkeypatch.setattr(runtime, "_source_event", source_event)
    runtime.bind_ingress(lambda event: pytest.fail("unexpected direct source event"), offer_user=offer_user)
    for text in ("first", "full", "after full"):
        endpoint.accept_raw({"text": text}, event_kind=EventKind.USER_MESSAGE)
    queued = runtime.mailbox.drain()
    assert len(compiled) == len(queued) == len(wrapped) == 2
    assert compiled[1] is queued[0].payload
    assert wrapped == [event.payload for event in queued]
    assert [item.event.payload.text for item in (compiled[0], *wrapped)] == ["first", "full", "after full"]


def test_endpoint_ingress_preserves_worker_and_replacement_order() -> None:
    from pal.shared import EventKind

    async def run():
        runtime = ChannelRuntime()
        old = _endpoint("origin")
        runtime.register_endpoint(old)
        received = []

        def offer(event):
            received.append(event.payload.event.payload["text"])
            return True

        runtime.bind_ingress(offer)
        await asyncio.to_thread(old.accept_raw, {"text": "from worker"}, event_kind=EventKind.USER_MESSAGE)
        replacement = _endpoint("origin")
        await runtime.replace_endpoint_async(replacement)
        replacement.accept_raw({"text": "after replacement"}, event_kind=EventKind.USER_MESSAGE)
        assert not received
        runtime.sync_endpoints()
        assert [e.payload.event.payload["text"] for e in runtime.mailbox.drain()] == ["from worker", "after replacement"]
        replacement.accept_raw({"text": "direct"}, event_kind=EventKind.USER_MESSAGE)
        old.accept_raw({"text": "retired"}, event_kind=EventKind.USER_MESSAGE)
        assert received == ["direct"]
        assert old.has_pending()
        runtime.bind_ingress(None)
        replacement.accept_raw({"text": "unbound"}, event_kind=EventKind.USER_MESSAGE)
        assert replacement.has_pending()

    asyncio.run(run())


def test_custom_endpoint_poll_keeps_its_ingress_transformation() -> None:
    from pal.shared import EventKind

    class ReversePoll(_Endpoint):
        def poll(self):
            return super().poll()[::-1]

    runtime = ChannelRuntime()
    endpoint = ReversePoll(endpoint=_endpoint("origin").endpoint)
    runtime.register_endpoint(endpoint)
    runtime.bind_ingress(lambda _: pytest.fail("bypassed provider poll"))
    for text in ("first", "second"):
        endpoint.accept_raw({"text": text}, event_kind=EventKind.USER_MESSAGE)
    runtime.sync_endpoints()
    assert [event.payload.event.payload["text"] for event in runtime.inbox] == ["second", "first"]
