"""Native endpoint lifecycle: exhaustive legacy parity and real channel composition."""
from __future__ import annotations

import asyncio
from itertools import product

import pytest

from pal.channel.lifecycle import (
    EndpointHubAction, EndpointHubInvariantError, EndpointHubSnapshot,
    EndpointHubState, reduce_endpoint_hub,
)
from pal.channel.native_hub import NativeHubDirectory, NativeDirectoryLifecycle, native_endpoint_hub_factory, reduce_native_endpoint_hub
from pal.channel.native_buffer import native_delivery_buffer_factory
from pal.channel.runtime import ChannelRuntime
from pal.channel.contracts import EndpointConfig, QueuedReply, ResponseHandle
from tests.test_channel_lifecycle import _endpoint, _FailingStartEndpoint
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_hub_reducer_matches_all_legacy_inputs(native_module):
    accepted = refused = 0
    for state, physical, transport, published, intent, empty in product(
            EndpointHubState, *([(False, True)] * 5)):
        source = EndpointHubSnapshot(state, physical, transport, published, intent)
        for action in EndpointHubAction:
            try:
                expected = reduce_endpoint_hub(source, action, buffer_empty=empty)
            except EndpointHubInvariantError:
                with pytest.raises(EndpointHubInvariantError):
                    reduce_native_endpoint_hub(native_module, source, action, buffer_empty=empty)
                refused += 1
            else:
                assert reduce_native_endpoint_hub(native_module, source, action, buffer_empty=empty) == expected
                accepted += 1
    assert accepted and refused and accepted + refused == 8 * 32 * 13


def test_native_hub_exact_candidate_ticket_and_abort(native_module):
    owner = native_module.ChannelHubLifecycle(1)
    absent = (0, False, False, False, False)
    assert owner.read() == (0, absent, 0)
    code, candidate, ticket = owner.prepare((0, True))
    assert (code, candidate) == (0, (1, True, False, False, False)) and ticket
    assert owner.read() == (0, candidate, ticket)
    assert owner.prepare((0, True))[0] == 3
    assert owner.commit((ticket + 1, True))[0] == 4
    assert owner.read() == (0, candidate, ticket)
    assert owner.abort((ticket, True)) == (0, absent, 0)
    assert owner.abort((ticket, True))[0] == 4
    code, candidate, second = owner.prepare((0, True))
    assert code == 0 and second != ticket
    assert owner.commit((ticket, True))[0] == 4
    assert owner.commit((second, True)) == (0, candidate, 0)


@pytest.mark.parametrize("directory", [False, True])
def test_native_channel_runtime_drains_preserves_publication_and_rolls_back(native_module, directory):
    runtime = ChannelRuntime(hub_lifecycle_factory=None if directory else native_endpoint_hub_factory(native_module),
                                 native_hub_directory=NativeHubDirectory(native_module) if directory else None,
                                 hub_buffer_factory=native_delivery_buffer_factory(native_module))
    hub = runtime.ensure_endpoint_hub("origin", provider_id="demo")
    assert hub.native_lifecycle is not None
    endpoint = _endpoint("origin")
    endpoint.disable()
    item = QueuedReply(reply_id="buffered", response_handle=ResponseHandle(endpoint_id="origin"),
                       endpoint=endpoint.endpoint, text="survive attach")
    hub.append("reply", item.reply_id, item)
    runtime.register_endpoint(endpoint)
    assert hub.state == EndpointHubState.DRAINING
    assert not runtime.publish_endpoint("origin")
    assert hub.publish_when_ready and not hub.published
    endpoint.enable()
    runtime.sync_endpoints()
    assert hub.state == EndpointHubState.ATTACHED and hub.published and not hub.buffer
    before = hub.snapshot

    def fail_projection():
        assert not hub.snapshot.published
        assert not hub.published
        raise RuntimeError("projection failed")

    runtime.on_hub_visibility_changed = fail_projection
    with pytest.raises(RuntimeError, match="projection failed"):
        runtime.withdraw_endpoint("origin")
    assert hub.snapshot == before
    assert hub.published and hub.publish_when_ready
    runtime.on_hub_visibility_changed = None
    assert runtime.withdraw_endpoint("origin")
    assert runtime.publish_endpoint("origin")
    assert runtime.remove_endpoint("origin")
    assert hub.state == EndpointHubState.DETACHED
    assert not hub.transport_present and not hub.published and not hub.publish_when_ready
    assert hub.snapshot == hub.native_lifecycle.read()


@pytest.mark.parametrize("directory", [False, True])
def test_native_channel_runtime_async_start_refusal_keeps_degraded_hub(native_module, directory):
    async def exercise():
        runtime = ChannelRuntime(hub_lifecycle_factory=None if directory else native_endpoint_hub_factory(native_module),
                                 native_hub_directory=NativeHubDirectory(native_module) if directory else None,
                                 hub_buffer_factory=native_delivery_buffer_factory(native_module))
        hub = runtime.ensure_endpoint_hub("origin", provider_id="demo")
        await runtime.start_async()
        endpoint = _FailingStartEndpoint(endpoint=EndpointConfig(
            endpoint_id="origin", channel_kind="demo", binding_key="demo:origin",
        ))
        with pytest.raises(RuntimeError, match="startup failed"):
            await runtime.replace_endpoint_async(endpoint)
        assert runtime.get_endpoint("origin") is None
        assert hub.state == EndpointHubState.DEGRADED and not hub.published
        assert hub.snapshot == hub.native_lifecycle.read()

    asyncio.run(exercise())


def test_native_physical_hub_directory_pins_generation_and_metadata(native_module):
    directory = NativeHubDirectory(native_module)
    runtime = ChannelRuntime(native_hub_directory=directory, hub_buffer_factory=native_delivery_buffer_factory(native_module))
    recovery = runtime.ensure_endpoint_hub("recovery", provider_id="system", channel_kind="a", binding_key="local")
    runtime.set_recovery_endpoint("recovery")
    hub = runtime.ensure_endpoint_hub("origin", provider_id="first", channel_kind="z", binding_key="binding")
    assert isinstance(hub.native_lifecycle, NativeDirectoryLifecycle)
    pin = hub.native_lifecycle.pin
    assert runtime.list_endpoint_hubs() == (recovery, hub)
    assert runtime.ensure_endpoint_hub("origin", provider_id="second") is hub
    assert hub.provider_id == "second" and hub.channel_kind == "z" and hub.binding_key == "binding"
    assert runtime.begin_endpoint_transition("origin") == 1
    assert runtime.begin_endpoint_transition("origin") == 1
    runtime.fail_endpoint_transition("origin", "fixture startup failure")
    assert directory.lookup("origin").last_error == "fixture startup failure"
    assert runtime.inspect_endpoint_hub("origin")["transition_epoch"] == 1
    assert not runtime.remove_endpoint_hub("recovery")
    assert runtime.remove_endpoint_hub("origin")
    assert runtime.get_endpoint_hub("origin") is None
    recreated = runtime.ensure_endpoint_hub("origin", provider_id="third", channel_kind="z")
    assert recreated is not hub and recreated.native_lifecycle.pin != pin
    assert recreated.transition_epoch == 0 and recreated.last_error == ""
    with pytest.raises(EndpointHubInvariantError, match="stale"):
        hub.update_identity(provider="old")
    with pytest.raises(EndpointHubInvariantError, match="stale"):
        hub.set_error("old error")
    with pytest.raises(EndpointHubInvariantError, match="stale"):
        _ = hub.snapshot
    assert runtime.get_endpoint_hub("origin").provider_id == "third"
    assert directory.list()[1] == recovery.native_lifecycle.pin
    assert runtime.list_endpoint_hubs() == (recovery, recreated)


def test_native_directory_owner_loop_preserves_publication_epoch_and_abort(native_module):
    async def exercise():
        directory = NativeHubDirectory(native_module)
        runtime = ChannelRuntime(native_hub_directory=directory, hub_buffer_factory=native_delivery_buffer_factory(native_module))
        await runtime.start_async()
        hub = await asyncio.to_thread(runtime.ensure_endpoint_hub, "worker", provider_id="fixture", channel_kind="demo")
        endpoint = _endpoint("worker")
        await asyncio.to_thread(runtime.register_endpoint, endpoint)
        assert await asyncio.to_thread(runtime.publish_endpoint, "worker")
        assert hub.transition_epoch == 1
        assert await asyncio.to_thread(runtime.list_endpoint_hubs, published_only=True) == (hub,)
        before = hub.snapshot

        def reject():
            # Candidate lifecycle is visible for projection, but the
            # transition serial advances only after the commit receipt.
            assert runtime.list_endpoint_hubs(published_only=True) == ()
            assert hub.transition_epoch == 1
            raise RuntimeError("reject native publication")

        runtime.on_hub_visibility_changed = reject
        with pytest.raises(RuntimeError, match="reject native publication"):
            await asyncio.to_thread(runtime.begin_endpoint_transition, "worker")
        assert hub.snapshot == before and hub.transition_epoch == 1
        runtime.on_hub_visibility_changed = None
        assert await asyncio.to_thread(runtime.begin_endpoint_transition, "worker") == 2
        assert directory.lookup("worker").transition_epoch == 2
        await runtime.stop_async()

    asyncio.run(exercise())
