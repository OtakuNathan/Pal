"""Native endpoint lifecycle: exhaustive legacy parity and real channel composition."""
from __future__ import annotations

import asyncio
from itertools import product

import pytest

from pal.channel.lifecycle import (
    EndpointHubAction, EndpointHubInvariantError, EndpointHubSnapshot,
    EndpointHubState, reduce_endpoint_hub,
)
from pal.channel.native_hub import native_endpoint_hub_factory, reduce_native_endpoint_hub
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


def test_native_channel_runtime_drains_preserves_publication_and_rolls_back(native_module):
    runtime = ChannelRuntime(hub_lifecycle_factory=native_endpoint_hub_factory(native_module),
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


def test_native_channel_runtime_async_start_refusal_keeps_degraded_hub(native_module):
    async def exercise():
        runtime = ChannelRuntime(hub_lifecycle_factory=native_endpoint_hub_factory(native_module),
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
