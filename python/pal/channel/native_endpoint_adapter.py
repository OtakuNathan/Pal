"""Physical facade for an existing normalized ChannelEndpointQueueBase.

Only the endpoint's own transport hooks run here. The Native Resident is
the sole ordinary/control ingress owner. A refused ingress is reported
explicitly instead of falling back to the portable core mailbox.
"""
from __future__ import annotations

from collections.abc import Awaitable, Callable
from typing import TYPE_CHECKING

from pal.channel.native_turn_observer import TurnObserver

from pal.channel.native_physical_provider import IngressOffer, PhysicalBinding
from pal.channel.native_physical_queue import NativeBody, NativeFrame
from pal.shared.agent_io import ChannelDeliveryError, ChannelEnvelope, ResponseHandle

if TYPE_CHECKING:
    from pal.channel.channel_endpoint_queue_base import ChannelEndpointQueueBase


BodyProjection = Callable[[ChannelEnvelope], tuple[str, NativeBody]]
PhysicalRender = Callable[[ResponseHandle, tuple[NativeFrame, ...], str], Awaitable[None]]


class NativeEndpointAdapter:
    """Own the physical endpoint's exclusive ingress and lifecycle on its lane."""

    def __init__(
        self,
        binding: PhysicalBinding,
        endpoint: ChannelEndpointQueueBase,
        offer: IngressOffer,
        project: BodyProjection,
        render: PhysicalRender,
    ) -> None:
        if (
            endpoint.endpoint.endpoint_id != binding.endpoint
            or endpoint.endpoint.channel_kind != binding.kind
            or not endpoint.enabled or not endpoint.attached
            or endpoint.offer_ingress is not None or endpoint.physical_ingress_only
            or endpoint.on_ready is not None
            or endpoint.mailbox.has_pending()
            or endpoint.outbox or endpoint.attachment_outbox
            or endpoint.status_outbox or endpoint.stream_update_outbox
        ):
            raise ValueError("physical endpoint is not a fresh exact owner")
        self.binding = binding
        self.endpoint = endpoint
        self._offer = offer
        self._project = project
        self._render = render
        self._previous_classification = endpoint.defer_control_classification
        self._bound = False
        self._observations: TurnObserver | None = None

    def _unobserve(self) -> None:
        if self._observations:
            self._observations.close()
            self._observations = None

    def _ingress(self, endpoint: ChannelEndpointQueueBase, envelope: ChannelEnvelope) -> bool:
        if endpoint is not self.endpoint or not self._bound:
            raise ChannelDeliveryError("Physical ingress owner changed.", permanent=True, reason="native_ingress_owner")
        actor, body = self._project(envelope)
        # The endpoint's exclusive physical ingress mode converts a
        # refused offer to an explicit error, never a Python mailbox put.
        return self._offer(envelope, actor, body)

    async def start(self) -> None:
        if self._bound or self.endpoint.offer_ingress is not None:
            raise RuntimeError("physical endpoint already bound")
        self.endpoint.defer_control_classification = True
        self.endpoint.offer_ingress = self._ingress
        self.endpoint.physical_ingress_only = True
        self._bound = True
        await self.endpoint.start_async()
        self._observations = TurnObserver(self.binding.runtime_root, self.endpoint)

    async def render(self, handle: ResponseHandle, frames: tuple[NativeFrame, ...], kind: str) -> None:
        if not self._bound or handle.endpoint_id != self.binding.endpoint:
            raise ChannelDeliveryError("Physical reply owner changed.", permanent=True, reason="native_reply_owner")
        # The supplied provider-specific coroutine confirms actual
        # presentation, not enqueue into an additional outbox.
        await self._render(handle, frames, kind)

    async def quiesce(self) -> None:
        self._unobserve()
        pending = self.endpoint.quiesce_delivery_async()
        if pending is not None:
            await pending

    async def stop(self) -> None:
        self._unobserve()
        await self.endpoint.stop_async()
        if self._bound:
            # Do not silently withdraw another owner's hook.
            if self.endpoint.offer_ingress != self._ingress or not self.endpoint.physical_ingress_only:
                raise RuntimeError("physical endpoint ingress ownership changed")
            if (self.endpoint.mailbox.has_pending() or self.endpoint.outbox or self.endpoint.attachment_outbox
                    or self.endpoint.status_outbox or self.endpoint.stream_update_outbox):
                raise RuntimeError("physical endpoint retained portable queue work")
            self.endpoint.physical_ingress_only = False
            self.endpoint.offer_ingress = None
            self.endpoint.defer_control_classification = self._previous_classification
            self._bound = False
