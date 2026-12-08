from __future__ import annotations

from pal.channel.cleanup import OwnedLifecycleStep

from pal.foundation.diagnostics import exception_report

import asyncio
import inspect
import logging
import time
from threading import get_ident
from copy import deepcopy
from collections import deque
from collections.abc import Callable
from dataclasses import InitVar, dataclass, field, replace
from typing import Any, Literal, TYPE_CHECKING
from uuid import uuid4

from pal.channel.contracts import (
    ChannelAdapter,
    ChannelDeliveryError,
    ChannelEnvelope,
    ChannelMessage,
    ChannelMessageReceipt,
    ChannelRuntimePort,
    ChannelStreamUpdate,
    QueuedAttachment,
    QueuedReply,
    QueuedStatus,
    QueuedStreamUpdate,
    ResponseHandle,
    TurnDeliveryBinding,
)
from pal.channel.channel_endpoint_queue_base import (
    TRANSIENT_REPLY_FAILURE_REPORT_INTERVAL_SECONDS,
    ChannelEndpointBase,
)
from pal.core.mailbox import Mailbox
from pal.foundation import AttachmentSpec, EventEnvelope
from pal.shared import ChannelStreamUpdateKind, EventKind, SourceKind
from pal.channel.ingress import ChannelIngressCompiler
from pal.channel.native_hub import NativeEndpointHubLifecycle, NativeDirectoryLifecycle, NativeHubDirectory, NativeHubRow
from pal.channel.native_user_route import NativeUserRoute
from pal.channel.native_buffer import NativeDeliveryBuffer, NativeFallbackQueue
from pal.channel.delivery_buffer import (
    BufferedChannelDelivery, ENDPOINT_HUB_BUFFER_MAX_ITEMS, ENDPOINT_HUB_BUFFER_MAX_TEXT_BYTES,
    FallbackReplyKind, FallbackReplyOutcome,
)

if TYPE_CHECKING:
    from pal.control.contracts import ControlRoute
from pal.channel.lifecycle import (
    ABSENT_ENDPOINT_HUB_SNAPSHOT,
    EndpointHubAction,
    EndpointHubInvariantError,
    EndpointHubSnapshot,
    EndpointHubState,
    reduce_endpoint_hub,
    validate_endpoint_hub_snapshot,
)


@dataclass
class ChannelEndpointHub:
    """Physical endpoint identity and backpressure buffer.

    A hub exists for as long as its provider is physically discoverable.  The
    transport instance and the LLM-visible capability may come and go without
    destroying this delivery boundary.
    """

    endpoint_id: str
    provider_id: str = ""
    channel_kind: str = ""
    binding_key: str = ""
    physical_present: bool = False
    transport_present: bool = False
    published: bool = False
    publish_when_ready: bool = False
    state: EndpointHubState = EndpointHubState.ABSENT
    transition_epoch: int = 0
    next_sequence: int = 1
    buffer: deque[BufferedChannelDelivery] | NativeDeliveryBuffer = field(default_factory=deque)
    transport_backlog: deque[dict[str, Any]] = field(default_factory=deque)
    buffered_text_bytes: int = 0
    overflowed: bool = False
    last_error: str = ""
    native_lifecycle: NativeEndpointHubLifecycle | None = field(default=None, repr=False)

    @property
    def snapshot(self) -> EndpointHubSnapshot:
        observed = EndpointHubSnapshot(
            state=self.state,
            physical_present=self.physical_present,
            transport_present=self.transport_present,
            published=self.published,
            publish_when_ready=self.publish_when_ready,
        )
        if self.native_lifecycle is not None:
            authoritative = self.native_lifecycle.read()
            if authoritative != observed:
                raise EndpointHubInvariantError("native endpoint hub facade observation diverged")
            self._observe_native_identity()
            return authoritative
        return observed

    def _observe_snapshot(self, target: EndpointHubSnapshot) -> None:
        # Detached facade fields for the existing channel adapters. In the
        # native profile only the owner receipt decides these values.
        self.state = target.state
        self.physical_present = target.physical_present
        self.transport_present = target.transport_present
        self.published = target.published
        self.publish_when_ready = target.publish_when_ready
        self._observe_native_identity()

    def _observe_native_identity(self) -> None:
        if isinstance(self.native_lifecycle, NativeDirectoryLifecycle):
            row = self.native_lifecycle.row
            self.provider_id = row.provider_id
            self.channel_kind = row.channel_kind
            self.binding_key = row.binding_key
            self.transition_epoch = row.transition_epoch
            self.last_error = row.last_error

    def update_identity(self, provider: str = "", kind: str = "", binding: str = "") -> None:
        if not (provider or kind or binding):
            return
        if isinstance(self.native_lifecycle, NativeDirectoryLifecycle):
            self.native_lifecycle.update_identity(provider, kind, binding)
            self._observe_native_identity()
        else:
            if provider:
                self.provider_id = provider
            if kind:
                self.channel_kind = kind
            if binding:
                self.binding_key = binding

    def set_error(self, text: str) -> None:
        if isinstance(self.native_lifecycle, NativeDirectoryLifecycle):
            self.native_lifecycle.set_diagnostic(text)
            self._observe_native_identity()
        else:
            self.last_error = text

    def apply(self, action: EndpointHubAction | str, *, provisional: bool = False) -> EndpointHubSnapshot:
        if self.native_lifecycle is not None:
            target = self.native_lifecycle.apply(action, buffer_empty=not self.buffer, provisional=provisional)
        else:
            target = reduce_endpoint_hub(self.snapshot, action, buffer_empty=not self.buffer)
        self._observe_snapshot(target)
        return target

    def commit(self) -> None:
        if self.native_lifecycle is not None:
            self._observe_snapshot(self.native_lifecycle.commit(buffer_empty=not self.buffer))

    def restore(self, snapshot: EndpointHubSnapshot) -> None:
        """Restore the exact pre-action snapshot after an atomic projection abort."""
        if self.native_lifecycle is not None:
            snapshot = self.native_lifecycle.abort(snapshot, buffer_empty=not self.buffer)
        else:
            validate_endpoint_hub_snapshot(snapshot, buffer_empty=not self.buffer)
        self._observe_snapshot(snapshot)

    def _observe_buffer(self) -> None:
        if isinstance(self.buffer, NativeDeliveryBuffer):
            _, self.next_sequence, _, self.buffered_text_bytes, self.overflowed = self.buffer.stats

    def append(
        self,
        delivery_kind: Literal["reply", "stream", "status", "attachment"],
        delivery_id: str,
        item: QueuedReply | QueuedStreamUpdate | QueuedStatus | QueuedAttachment,
    ) -> None:
        if isinstance(self.buffer, NativeDeliveryBuffer):
            self.buffer.append(delivery_kind, delivery_id, item)
            self._observe_buffer()
            return
        delivery = BufferedChannelDelivery(
            sequence=self.next_sequence,
            delivery_kind=delivery_kind,
            delivery_id=delivery_id,
            item=item,
        )
        self.next_sequence += 1
        if self._coalesce(delivery):
            return
        self.buffer.append(delivery)
        self.buffered_text_bytes += delivery.text_bytes
        if (
            len(self.buffer) > ENDPOINT_HUB_BUFFER_MAX_ITEMS
            or self.buffered_text_bytes > ENDPOINT_HUB_BUFFER_MAX_TEXT_BYTES
        ):
            self.overflowed = True

    def popleft(self, *, expected: BufferedChannelDelivery | None = None) -> BufferedChannelDelivery:
        if isinstance(self.buffer, NativeDeliveryBuffer):
            delivery = self.buffer.popleft(expected=expected)
            self._observe_buffer()
            return delivery
        delivery = self.buffer.popleft()
        self.buffered_text_bytes = max(0, self.buffered_text_bytes - delivery.text_bytes)
        return delivery

    def claim_delivery(self) -> BufferedChannelDelivery | None:
        if isinstance(self.buffer, NativeDeliveryBuffer):
            result = self.buffer.claim_head()
            self._observe_buffer()
            return result
        return self.buffer[0] if self.buffer else None

    def settle_delivery(self, delivery: BufferedChannelDelivery, *, accepted: bool) -> None:
        if isinstance(self.buffer, NativeDeliveryBuffer):
            self.buffer.settle_head(delivery, accepted=accepted)
            self._observe_buffer()
        elif accepted:
            self.popleft(expected=delivery)

    def mark_unresolved_delivery(self) -> None:
        if isinstance(self.buffer, NativeDeliveryBuffer):
            self.buffer.mark_unresolved_claim()

    def reset_buffer_pressure(self) -> None:
        if isinstance(self.buffer, NativeDeliveryBuffer):
            self.buffer.reset_pressure()
            self._observe_buffer()
            return
        self.overflowed = (
            len(self.buffer) > ENDPOINT_HUB_BUFFER_MAX_ITEMS
            or self.buffered_text_bytes > ENDPOINT_HUB_BUFFER_MAX_TEXT_BYTES
        )

    def discard_streams(self, response_handle: ResponseHandle) -> None:
        if isinstance(self.buffer, NativeDeliveryBuffer):
            self.buffer.discard_streams(response_handle)
            self._observe_buffer()
            return
        retained: deque[BufferedChannelDelivery] = deque()
        while self.buffer:
            delivery = self.popleft()
            item = delivery.item
            if (delivery.delivery_kind == "stream" and isinstance(item, QueuedStreamUpdate)
                    and item.response_handle == response_handle):
                continue
            retained.append(delivery)
            self.buffered_text_bytes += delivery.text_bytes
        self.buffer = retained

    def _coalesce(self, delivery: BufferedChannelDelivery) -> bool:
        if isinstance(self.buffer, NativeDeliveryBuffer):
            raise EndpointHubInvariantError("legacy coalescing cannot own native delivery slots")
        if not self.buffer:
            return False
        previous = self.buffer[-1]
        if delivery.delivery_kind == "stream" and previous.delivery_kind == "stream":
            prior = previous.item
            current = delivery.item
            if (
                isinstance(prior, QueuedStreamUpdate)
                and isinstance(current, QueuedStreamUpdate)
                and prior.response_handle == current.response_handle
                and prior.update.kind == ChannelStreamUpdateKind.TEXT_DELTA
                and current.update.kind == ChannelStreamUpdateKind.TEXT_DELTA
                and prior.update.tool_call is None
                and current.update.tool_call is None
            ):
                combined = QueuedStreamUpdate(
                    update_id=prior.update_id,
                    response_handle=prior.response_handle,
                    endpoint=prior.endpoint,
                    update=ChannelStreamUpdate(
                        kind=ChannelStreamUpdateKind.TEXT_DELTA,
                        text=f"{prior.update.text}{current.update.text}",
                        reasoning_text=f"{prior.update.reasoning_text}{current.update.reasoning_text}",
                    ),
                    attempts=max(prior.attempts, current.attempts),
                )
                self.buffered_text_bytes = max(
                    0,
                    self.buffered_text_bytes - previous.text_bytes,
                )
                replacement = BufferedChannelDelivery(
                    sequence=previous.sequence,
                    delivery_kind="stream",
                    delivery_id=prior.update_id,
                    item=combined,
                    queued_at=previous.queued_at,
                )
                self.buffer[-1] = replacement
                self.buffered_text_bytes += replacement.text_bytes
                if self.buffered_text_bytes > ENDPOINT_HUB_BUFFER_MAX_TEXT_BYTES:
                    self.overflowed = True
                return True
        if delivery.delivery_kind == "status" and previous.delivery_kind == "status":
            prior = previous.item
            current = delivery.item
            if (
                isinstance(prior, QueuedStatus)
                and isinstance(current, QueuedStatus)
                and prior.response_handle == current.response_handle
                and prior.kind == current.kind
                and (
                    current.kind not in {"typing_start", "working_stop"}
                    or (prior.payload.get("typing_owner") or prior.payload.get("turn_id"))
                    == (current.payload.get("typing_owner") or current.payload.get("turn_id"))
                )
                and current.kind in {"typing_start", "working_stop", "control_catalog", "llm_waiting"}
            ):
                self.buffered_text_bytes = max(
                    0,
                    self.buffered_text_bytes - previous.text_bytes,
                )
                replacement = BufferedChannelDelivery(
                    sequence=previous.sequence,
                    delivery_kind="status",
                    delivery_id=current.status_id,
                    item=current,
                    queued_at=previous.queued_at,
                )
                self.buffer[-1] = replacement
                self.buffered_text_bytes += replacement.text_bytes
                if self.buffered_text_bytes > ENDPOINT_HUB_BUFFER_MAX_TEXT_BYTES:
                    self.overflowed = True
                return True
        return False


@dataclass
class ChannelAdapterRegistry:
    adapters: dict[str, ChannelAdapter] = field(default_factory=dict)

    def register(self, adapter: ChannelAdapter) -> None:
        self.adapters[adapter.channel_kind] = adapter

    def get(self, channel_kind: str) -> ChannelAdapter | None:
        return self.adapters.get(channel_kind)


@dataclass
class ChannelEndpointRegistry:
    # ChannelRuntime owns the parent management layer for endpoint instances.
    # Endpoint nodes can report their own state, but attach/detach and top-level
    # enable/disable decisions are mediated here.
    endpoints: dict[str, ChannelEndpointBase] = field(default_factory=dict)

    def register(self, endpoint: ChannelEndpointBase) -> None:
        self.endpoints[endpoint.endpoint.endpoint_id] = endpoint

    def unregister(self, endpoint_id: str) -> ChannelEndpointBase | None:
        return self.endpoints.pop(endpoint_id, None)

    def get(self, endpoint_id: str) -> ChannelEndpointBase | None:
        return self.endpoints.get(endpoint_id)

    def values(self) -> tuple[ChannelEndpointBase, ...]:
        return tuple(self.endpoints.values())


@dataclass
class ChannelRuntime(ChannelRuntimePort):
    user_route_path: Any = None
    _last_user_route: Any = None
    native_user_route: NativeUserRoute | None = field(default=None, repr=False)
    _reply_waiters: dict[str, asyncio.Future] = field(default_factory=dict, init=False, repr=False)
    adapter_registry: ChannelAdapterRegistry = field(default_factory=ChannelAdapterRegistry)
    endpoint_registry: ChannelEndpointRegistry = field(default_factory=ChannelEndpointRegistry)
    mailbox: Mailbox[EventEnvelope] = field(default_factory=Mailbox)
    outbox: deque[QueuedReply] | NativeFallbackQueue[QueuedReply] = field(default_factory=deque)
    attachment_outbox: deque[QueuedAttachment] | NativeFallbackQueue[QueuedAttachment] = field(default_factory=deque)
    status_outbox: deque[QueuedStatus] | NativeFallbackQueue[QueuedStatus] = field(default_factory=deque)
    stream_update_outbox: deque[QueuedStreamUpdate] | NativeFallbackQueue[QueuedStreamUpdate] = field(default_factory=deque)
    endpoint_hubs: dict[str, ChannelEndpointHub] = field(default_factory=dict)
    hub_lifecycle_factory: Callable[[], NativeEndpointHubLifecycle] | None = field(default=None, repr=False)
    hub_buffer_factory: Callable[[], NativeDeliveryBuffer] | None = field(default=None, repr=False)
    native_fallback_module: InitVar[object | None] = None
    native_hub_directory: NativeHubDirectory | None = field(default=None, repr=False)
    recovery_endpoint_id: str = ""
    on_hub_visibility_changed: Callable[[], None] | None = None
    on_ready: Callable[[], None] | None = None
    control_catalog_payload: dict[str, object] | None = None
    runtime_state: dict[str, object] = field(default_factory=lambda: {"sleeping": False})
    ingress_compiler: ChannelIngressCompiler | None = None
    # Native host installs a human-only classifier before any ingress starts.
    # The legacy providers may still mark explicitly structured slash inputs.
    control_candidate: Callable[[str, bool], bool] | None = field(default=None, repr=False)
    _reported_outbox_failures: dict[str, tuple[str, float]] = field(
        default_factory=dict,
        init=False,
        repr=False,
    )
    _user_ingress_offer: Callable[[ChannelEnvelope], bool] | None = field(default=None, init=False, repr=False)
    _ingress_offer: Callable[[EventEnvelope], bool] | None = field(default=None, init=False, repr=False)
    _ingress_thread: int | None = field(default=None, init=False, repr=False)
    _loop: asyncio.AbstractEventLoop | None = field(default=None, init=False, repr=False)
    _started: bool = field(default=False, init=False, repr=False)
    _removal_tasks: dict[str, asyncio.Task] = field(default_factory=dict, init=False, repr=False)
    _replacement_tasks: dict[str, asyncio.Task] = field(default_factory=dict, init=False, repr=False)
    _pending_endpoint_cleanup: dict[str, tuple[Any, OwnedLifecycleStep]] = field(default_factory=dict, init=False, repr=False)
    _stopped_endpoints: dict[str, Any] = field(default_factory=dict, init=False, repr=False)

    def __post_init__(self, native_fallback_module: object | None = None) -> None:
        if self.native_hub_directory is not None and (self.hub_lifecycle_factory is not None or self.endpoint_hubs or self.recovery_endpoint_id):
            raise EndpointHubInvariantError("native physical hub directory requires exclusive empty initial ownership")
        if native_fallback_module is not None:
            if self.outbox or self.attachment_outbox or self.status_outbox or self.stream_update_outbox:
                raise EndpointHubInvariantError("native fallback queues require empty initial storage")
            self.outbox = NativeFallbackQueue[QueuedReply](native_fallback_module, "reply")
            self.attachment_outbox = NativeFallbackQueue[QueuedAttachment](native_fallback_module, "attachment")
            self.status_outbox = NativeFallbackQueue[QueuedStatus](native_fallback_module, "status")
            self.stream_update_outbox = NativeFallbackQueue[QueuedStreamUpdate](native_fallback_module, "stream")
        self.mailbox.on_put = self._notify_ready

    def bind_ingress(self, offer: Callable[[EventEnvelope], bool] | None, *,
                     offer_user: Callable[[ChannelEnvelope], bool] | None = None) -> None:
        self._ingress_offer = offer
        self._user_ingress_offer = offer_user if offer is not None else None
        self._ingress_thread = get_ident() if offer is not None else None
        for endpoint in self.list_endpoints():
            self._bind_endpoint_ingress(endpoint)

    def _bind_endpoint_ingress(self, endpoint: ChannelEndpointBase) -> None:
        endpoint.defer_control_classification = self.control_candidate is not None
        # A provider overriding poll owns its transformation at drain time.
        endpoint.offer_ingress = (self._accept_endpoint_ingress if self._ingress_offer is not None
                                  and type(endpoint).poll is ChannelEndpointBase.poll else None)

    def _accept_endpoint_ingress(self, endpoint: ChannelEndpointBase, envelope: ChannelEnvelope) -> bool:
        if get_ident() != self._ingress_thread:
            return False
        endpoint_id = endpoint.endpoint.endpoint_id
        hub = self.endpoint_hubs.get(endpoint_id)
        if (hub is None or hub.state != EndpointHubState.ATTACHED or hub.buffer or hub.transport_backlog
                or self.get_endpoint(endpoint_id) is not endpoint):
            return False
        self.emit(envelope)
        return True

    def remember_user_route(self, route: ControlRoute) -> None:
        if self.native_user_route is not None:
            self.native_user_route.save(route)
            return
        from pal.channel.user_route import save_user_route
        if self.user_route_path is not None:
            save_user_route(self.user_route_path, route)
        self._last_user_route = route

    def last_user_route(self) -> ControlRoute | None:
        if self.native_user_route is not None:
            return self.native_user_route.read()
        from pal.channel.user_route import load_user_route
        if self._last_user_route is None and self.user_route_path is not None:
            self._last_user_route = load_user_route(self.user_route_path)
        return self._last_user_route

    async def wait_for_reply(self, reply_id: str, *, timeout: float = 30.0) -> bool:
        future = asyncio.get_running_loop().create_future()
        self._reply_waiters[reply_id] = future
        self._notify_ready()
        try:
            return bool(await asyncio.wait_for(future, timeout=timeout))
        except asyncio.TimeoutError:
            return False
        finally:
            self._reply_waiters.pop(reply_id, None)

    def register_endpoint(self, endpoint: ChannelEndpointBase) -> None:
        if self.native_hub_directory is not None:
            self._call_on_owner_loop(lambda: self._register_endpoint(endpoint))
        else:
            self._register_endpoint(endpoint)

    def _register_endpoint(self, endpoint: ChannelEndpointBase) -> None:
        endpoint_id = endpoint.endpoint.endpoint_id
        try:
            current = asyncio.current_task()
        except RuntimeError:
            current = None
        replacement = self._replacement_tasks.get(endpoint_id)
        if (endpoint_id in self._pending_endpoint_cleanup or endpoint_id in self._removal_tasks
                or (replacement is not None and replacement is not current)):
            raise RuntimeError("endpoint lifecycle cleanup is pending")
        self._bind_endpoint_ready(endpoint)
        hub = self.ensure_endpoint_hub(
            endpoint.endpoint.endpoint_id,
            channel_kind=endpoint.endpoint.channel_kind,
            binding_key=endpoint.endpoint.binding_key,
        )
        owns_transition = hub.state != EndpointHubState.TRANSITIONING
        if owns_transition:
            self._begin_endpoint_transition(hub.endpoint_id, provider_id=hub.provider_id)
        self.endpoint_registry.register(endpoint)
        self._apply_hub_action(hub, EndpointHubAction.REGISTER_TRANSPORT)
        if owns_transition:
            self._complete_endpoint_transition(hub.endpoint_id)

    def _bind_endpoint_ready(self, endpoint: ChannelEndpointBase) -> None:
        endpoint_id = endpoint.endpoint.endpoint_id
        endpoint.on_ready = lambda: self._notify_endpoint_ready(endpoint_id)
        self._bind_endpoint_ingress(endpoint)
        self._project_runtime_state(endpoint)

    def publish_core_event(self, topic: str, event: dict[str, object]) -> None:
        for endpoint in tuple(self.endpoint_registry.endpoints.values()):
            callback = getattr(endpoint, "on_core_event", None)
            if callable(callback):
                try:
                    callback(topic, deepcopy(event))
                except Exception:
                    logging.getLogger(__name__).exception("Channel core event projection failed")

    def publish_runtime_state(self, *, sleeping: bool, **state) -> None:
        """Broadcast resident state independently of the last conversation route.

        Keep the latest snapshot for replacement and newly attached endpoints.
        Providers own reconnect replay; this is not a chat/history delivery.
        """
        self.runtime_state = {"sleeping": sleeping, **state}
        for endpoint in tuple(self.endpoint_registry.endpoints.values()):
            self._project_runtime_state(endpoint)

    def _project_runtime_state(self, endpoint: ChannelEndpointBase) -> None:
        try:
            endpoint.on_runtime_state(deepcopy(self.runtime_state))
        except Exception:
            logging.getLogger(__name__).exception("Channel runtime state projection failed")

    def ensure_endpoint_hub(
        self,
        endpoint_id: str,
        *,
        provider_id: str = "",
        channel_kind: str = "",
        binding_key: str = "",
    ) -> ChannelEndpointHub:
        normalized = str(endpoint_id or "").strip()
        if not normalized:
            raise ValueError("channel endpoint_id is required")
        provider, kind, binding = str(provider_id or ""), str(channel_kind or ""), str(binding_key or "")
        def ensure() -> ChannelEndpointHub:
            hub = self.endpoint_hubs.get(normalized)
            if hub is not None:
                if self.native_hub_directory is not None:
                    if not isinstance(hub.native_lifecycle, NativeDirectoryLifecycle):
                        raise EndpointHubInvariantError("native physical hub facade lacks its generation")
                    if not (provider or kind or binding):
                        row = self.native_hub_directory.lookup(normalized)
                        if row is None:
                            raise EndpointHubInvariantError("native physical hub facade outlived its generation")
                        return self._observe_directory_row(row)
                hub.update_identity(provider, kind, binding)
                return hub
            buffer = self.hub_buffer_factory() if self.hub_buffer_factory is not None else deque()
            if self.native_hub_directory is not None:
                # Allocate the facade before acquiring the physical native
                # generation. Only the native directory performs discovery.
                hub = ChannelEndpointHub(endpoint_id=normalized, buffer=buffer)
                if self.native_hub_directory.lookup(normalized) is not None:
                    raise EndpointHubInvariantError("native physical hub already exists without a facade")
                row, created = self.native_hub_directory.ensure(normalized, provider, kind, binding)
                if not created:
                    raise EndpointHubInvariantError("native physical hub already exists without a facade")
                hub.native_lifecycle = self.native_hub_directory.bind(row)
                hub._observe_snapshot(row.snapshot)
            else:
                hub = ChannelEndpointHub(
                    endpoint_id=normalized, provider_id=provider, channel_kind=kind, binding_key=binding,
                    native_lifecycle=self.hub_lifecycle_factory() if self.hub_lifecycle_factory is not None else None,
                    buffer=buffer,
                )
                if hub.snapshot != ABSENT_ENDPOINT_HUB_SNAPSHOT:
                    raise EndpointHubInvariantError("new endpoint hub did not start absent")
                hub.apply(EndpointHubAction.DISCOVER)
            self.endpoint_hubs[normalized] = hub
            return hub
        if self.native_hub_directory is not None:
            return self._call_on_owner_loop(ensure)
        return ensure()

    def _observe_directory_row(self, row: NativeHubRow) -> ChannelEndpointHub:
        hub = self.endpoint_hubs.get(row.pin[0])
        if hub is None or not isinstance(hub.native_lifecycle, NativeDirectoryLifecycle) or hub.native_lifecycle.pin != row.pin:
            raise EndpointHubInvariantError("native physical hub directory has no exact facade")
        if row.snapshot != EndpointHubSnapshot(hub.state, hub.physical_present, hub.transport_present, hub.published, hub.publish_when_ready):
            raise EndpointHubInvariantError("native physical hub lifecycle observation diverged")
        hub.native_lifecycle.observe(row)
        hub._observe_native_identity()
        return hub

    def get_endpoint_hub(self, endpoint_id: str) -> ChannelEndpointHub | None:
        normalized = str(endpoint_id or "").strip()
        if self.native_hub_directory is None:
            return self.endpoint_hubs.get(normalized)
        def lookup() -> ChannelEndpointHub | None:
            directory = self.native_hub_directory
            assert directory is not None
            row = directory.lookup(normalized)
            if row is None:
                if normalized in self.endpoint_hubs:
                    raise EndpointHubInvariantError("native physical hub facade outlived its generation")
                return None
            return self._observe_directory_row(row)
        return self._call_on_owner_loop(lookup)

    def list_endpoint_hubs(self, *, published_only: bool = False) -> tuple[ChannelEndpointHub, ...]:
        if self.native_hub_directory is not None:
            def listed() -> tuple[ChannelEndpointHub, ...]:
                directory = self.native_hub_directory
                assert directory is not None
                rows, recovery = directory.list(published_only=published_only)
                if (recovery[0] if recovery else "") != self.recovery_endpoint_id:
                    raise EndpointHubInvariantError("native recovery endpoint observation diverged")
                if not published_only and len(rows) != len(self.endpoint_hubs):
                    raise EndpointHubInvariantError("native physical hub facade inventory diverged")
                return tuple(self._observe_directory_row(row) for row in rows)
            return self._call_on_owner_loop(listed)
        hubs = self.endpoint_hubs.values()
        if published_only:
            hubs = (hub for hub in hubs if hub.published)
        return tuple(sorted(hubs, key=lambda hub: (hub.channel_kind, hub.endpoint_id)))

    def set_recovery_endpoint(self, endpoint_id: str) -> None:
        normalized = str(endpoint_id or "").strip()
        def select() -> None:
            hub = self.endpoint_hubs.get(normalized)
            if hub is None:
                raise EndpointHubInvariantError(
                    f"recovery endpoint hub must exist before registration: {normalized!r}"
                )
            if self.native_hub_directory is not None:
                if not isinstance(hub.native_lifecycle, NativeDirectoryLifecycle):
                    raise EndpointHubInvariantError("native recovery endpoint lacks physical generation")
                self._observe_directory_row(self.native_hub_directory.recovery(hub.native_lifecycle.pin))
            self.recovery_endpoint_id = normalized
        if self.native_hub_directory is not None:
            self._call_on_owner_loop(select)
        else:
            select()

    def publish_endpoint(self, endpoint_id: str) -> bool:
        if self.native_hub_directory is not None:
            return bool(self._call_on_owner_loop(lambda: self._publish_endpoint(endpoint_id)))
        return self._publish_endpoint(endpoint_id)

    def _publish_endpoint(self, endpoint_id: str) -> bool:
        hub = self.endpoint_hubs.get(str(endpoint_id or "").strip())
        if hub is None:
            return False
        self._apply_hub_action(hub, EndpointHubAction.REQUEST_PUBLISH)
        return hub.published

    def publish_endpoint_when_ready(self, endpoint_id: str) -> bool:
        if self.native_hub_directory is not None:
            return bool(self._call_on_owner_loop(lambda: self._publish_endpoint_when_ready(endpoint_id)))
        return self._publish_endpoint_when_ready(endpoint_id)

    def _publish_endpoint_when_ready(self, endpoint_id: str) -> bool:
        hub = self.endpoint_hubs.get(str(endpoint_id or "").strip())
        if hub is None:
            return False
        before = hub.published
        self._apply_hub_action(hub, EndpointHubAction.REQUEST_PUBLISH)
        return not before and hub.published

    def withdraw_endpoint(self, endpoint_id: str) -> bool:
        if self.hub_lifecycle_factory is not None or self.native_hub_directory is not None:
            return bool(self._call_on_owner_loop(lambda: self._withdraw_endpoint(endpoint_id)))
        return self._withdraw_endpoint(endpoint_id)

    def _withdraw_endpoint(self, endpoint_id: str) -> bool:
        hub = self.endpoint_hubs.get(str(endpoint_id or "").strip())
        if hub is None:
            return False
        before = hub.published
        self._apply_hub_action(hub, EndpointHubAction.WITHDRAW)
        return before

    def _apply_hub_action(
        self,
        hub: ChannelEndpointHub,
        action: EndpointHubAction | str,
    ) -> EndpointHubSnapshot:
        before = hub.snapshot
        before_published = hub.published
        target = hub.apply(action, provisional=True)
        if before_published != target.published and self.on_hub_visibility_changed is not None:
            try:
                self.on_hub_visibility_changed()
            except Exception:
                # The execution registry keeps its previous generation when
                # projection fails. Restore the reducer snapshot to make the
                # hub and registry one atomic publication boundary.
                hub.restore(before)
                raise
        hub.commit()
        return target

    def remove_endpoint_hub(self, endpoint_id: str) -> bool:
        """Delete physical topology and reroute its backlog to recovery."""
        if self.native_hub_directory is not None:
            return bool(self._call_on_owner_loop(lambda: self._remove_endpoint_hub(endpoint_id)))
        return self._remove_endpoint_hub(endpoint_id)

    def _remove_endpoint_hub(self, endpoint_id: str) -> bool:
        normalized = str(endpoint_id or "").strip()
        hub = self.endpoint_hubs.get(normalized)
        if hub is None or normalized == self.recovery_endpoint_id:
            return False
        if self.owns_endpoint_transport(normalized):
            raise EndpointHubInvariantError(
                f"cannot remove physical endpoint while transport cleanup is owned: {normalized!r}"
            )
        recovery = self.endpoint_hubs.get(self.recovery_endpoint_id)
        if recovery is None:
            raise EndpointHubInvariantError(
                "cannot remove a physical endpoint without a recovery endpoint hub"
            )
        if hub.transport_present:
            if self.endpoint_registry.get(normalized) is not None:
                raise EndpointHubInvariantError(
                    f"cannot remove physical endpoint while transport is registered: {normalized!r}"
                )
            self._apply_hub_action(hub, EndpointHubAction.TRANSPORT_REMOVED)
        self.withdraw_endpoint(normalized)
        self._apply_hub_action(hub, EndpointHubAction.BEGIN_REMOVE)
        while hub.buffer:
            delivery = hub.popleft()
            recovery.append(
                delivery.delivery_kind,
                delivery.delivery_id,
                self._reroute_item(delivery.item, recovery, original_endpoint_id=normalized),
            )
        recovery.transport_backlog.extend(
            self._reroute_transport_backlog(
                tuple(hub.transport_backlog),
                original_endpoint_id=normalized,
            )
        )
        hub.transport_backlog.clear()
        recovery_endpoint = self.get_endpoint(self.recovery_endpoint_id)
        if recovery_endpoint is not None:
            self._restore_endpoint_transport_backlog(recovery, recovery_endpoint)
        if recovery.state == EndpointHubState.ATTACHED:
            self._flush_hub(recovery)
        self._apply_hub_action(hub, EndpointHubAction.REMOVE_COMPLETE)
        if self.native_hub_directory is not None:
            if not isinstance(hub.native_lifecycle, NativeDirectoryLifecycle):
                raise EndpointHubInvariantError("native physical hub lacks retirement generation")
            self.native_hub_directory.erase(hub.native_lifecycle.pin)
        self.endpoint_hubs.pop(normalized, None)
        self._notify_ready()
        return True

    @staticmethod
    def _reroute_transport_backlog(
        frames: tuple[dict[str, Any], ...],
        *,
        original_endpoint_id: str,
    ) -> tuple[dict[str, Any], ...]:
        """Turn orphaned provider frames into recovery-socket notifications."""

        request_targets: dict[str, str] = {}
        announced: set[str] = set()
        rerouted: list[dict[str, Any]] = []
        for source in frames:
            frame = dict(source)
            original_request_id = str(frame.get("request_id") or "<empty-request>")
            request_id = request_targets.setdefault(
                original_request_id,
                f"task-notification:recovery:{uuid4().hex}",
            )
            frame["request_id"] = request_id
            frame["_pal_recovery_from"] = original_endpoint_id
            frame_type = str(frame.get("type") or "")
            if frame_type == "tagged_message" and str(frame.get("text") or ""):
                frame["type"] = "text_delta"
                frame_type = "text_delta"
            if frame_type == "text_delta" and request_id not in announced:
                notice = (
                    f"[Delivery rerouted from removed channel "
                    f"{original_endpoint_id!r} to the recovery socket.]\n\n"
                )
                frame["text"] = f"{notice}{str(frame.get('text') or '')}"
                announced.add(request_id)
            rerouted.append(frame)
        return tuple(rerouted)

    def _require_hub(self, endpoint_id: str, *, provider_id: str = "") -> ChannelEndpointHub:
        normalized = str(endpoint_id or "").strip()
        hub = self.endpoint_hubs.get(normalized)
        if hub is None:
            raise EndpointHubInvariantError(
                f"endpoint hub is outside the physical lifecycle: {normalized!r}"
            )
        if provider_id:
            hub.update_identity(provider=str(provider_id))
        return hub

    def _delivery_hub(self, endpoint_id: str) -> ChannelEndpointHub:
        normalized = str(endpoint_id or "").strip()
        hub = self.endpoint_hubs.get(normalized)
        if hub is not None:
            return hub
        recovery = self.endpoint_hubs.get(self.recovery_endpoint_id)
        if recovery is not None:
            return recovery
        # Legacy adapters may emit to routes that are not provider-managed.
        # Do not pollute physical topology for that compatibility path.
        return ChannelEndpointHub(
            endpoint_id=normalized,
            physical_present=True,
            transport_present=True,
            state=EndpointHubState.ATTACHED,
        )

    def _reroute_item(
        self,
        item: QueuedReply | QueuedStreamUpdate | QueuedStatus | QueuedAttachment,
        hub: ChannelEndpointHub,
        *,
        original_endpoint_id: str,
    ) -> QueuedReply | QueuedStreamUpdate | QueuedStatus | QueuedAttachment:
        endpoint = self.get_endpoint(hub.endpoint_id)
        if endpoint is None:
            return item
        handle = endpoint.build_response_handle(
            reply_target=endpoint.derive_default_reply_target()
        )
        if isinstance(item, QueuedReply):
            notice = (
                f"[Delivery rerouted from removed channel {original_endpoint_id!r} "
                "to the recovery socket.]\n\n"
            )
            return replace(item, response_handle=handle, endpoint=endpoint.endpoint, text=f"{notice}{item.text}")
        return replace(item, response_handle=handle, endpoint=endpoint.endpoint)

    def _call_on_owner_loop(
        self,
        callback: Callable[[], Any],
        *,
        timeout_seconds: float = 10.0,
    ) -> Any:
        loop = self._loop
        if loop is None or not loop.is_running():
            return callback()
        try:
            running_loop = asyncio.get_running_loop()
        except RuntimeError:
            running_loop = None
        if running_loop is loop:
            return callback()

        async def _invoke() -> Any:
            return callback()

        future = asyncio.run_coroutine_threadsafe(_invoke(), loop)
        return future.result(timeout=timeout_seconds)

    def begin_endpoint_transition(self, endpoint_id: str, *, provider_id: str = "") -> int:
        return int(
            self._call_on_owner_loop(
                lambda: self._begin_endpoint_transition(endpoint_id, provider_id=provider_id)
            )
        )

    def _begin_endpoint_transition(self, endpoint_id: str, *, provider_id: str = "") -> int:
        hub = self._require_hub(endpoint_id, provider_id=provider_id)
        advance_epoch = hub.state != EndpointHubState.TRANSITIONING
        self._apply_hub_action(hub, EndpointHubAction.BEGIN_TRANSITION)
        if advance_epoch and not isinstance(hub.native_lifecycle, NativeDirectoryLifecycle):
            hub.transition_epoch += 1
        hub.reset_buffer_pressure()
        hub.set_error("")
        endpoint = self.get_endpoint(endpoint_id)
        if endpoint is not None:
            self._absorb_endpoint_outboxes(hub, endpoint)
        return hub.transition_epoch

    def begin_provider_transition(self, endpoint_ids: tuple[str, ...] | list[str], *, provider_id: str) -> dict[str, int]:
        normalized_ids = tuple(endpoint_ids)
        return dict(
            self._call_on_owner_loop(
                lambda: {
                    endpoint_id: self._begin_endpoint_transition(
                        endpoint_id,
                        provider_id=provider_id,
                    )
                    for endpoint_id in normalized_ids
                }
            )
        )

    def complete_endpoint_transition(self, endpoint_id: str) -> None:
        self._call_on_owner_loop(lambda: self._complete_endpoint_transition(endpoint_id))

    def _complete_endpoint_transition(self, endpoint_id: str) -> None:
        hub = self._require_hub(endpoint_id)
        self._apply_hub_action(hub, EndpointHubAction.BEGIN_DRAIN)
        hub.set_error("")
        self._flush_hub(hub)

    def complete_provider_transition(self, endpoint_ids: tuple[str, ...] | list[str]) -> None:
        normalized_ids = tuple(endpoint_ids)

        def _complete_all() -> None:
            for endpoint_id in normalized_ids:
                self._complete_endpoint_transition(endpoint_id)

        self._call_on_owner_loop(_complete_all)

    def fail_endpoint_transition(self, endpoint_id: str, error: str) -> None:
        def _fail() -> None:
            hub = self._require_hub(endpoint_id)
            hub.set_error(str(error or "endpoint transition failed"))
            if hub.state == EndpointHubState.ATTACHED:
                # Publication projection can fail before a transition commits.
                # The reducer has already restored the attached snapshot, so
                # preserve that working endpoint and the original diagnostic.
                return
            self._apply_hub_action(hub, EndpointHubAction.TRANSITION_FAILED)

        self._call_on_owner_loop(_fail)

    def mark_endpoint_detached(self, endpoint_id: str, *, reason: str = "") -> None:
        def _mark_detached() -> None:
            hub = self._require_hub(endpoint_id)
            self._apply_hub_action(hub, EndpointHubAction.DETACH_COMPLETE)
            hub.set_error(str(reason or ""))

        self._call_on_owner_loop(_mark_detached)

    def rollback_endpoint_transition(self, endpoint_id: str, *, attached: bool) -> None:
        def _rollback() -> None:
            hub = self._require_hub(endpoint_id)
            action = (
                EndpointHubAction.ROLLBACK_TRANSPORT
                if attached
                else EndpointHubAction.DETACH_COMPLETE
            )
            self._apply_hub_action(hub, action)
            hub.set_error("")
            if attached:
                self._flush_hub(hub)

        self._call_on_owner_loop(_rollback)

    def inspect_endpoint_hub(self, endpoint_id: str) -> dict[str, Any]:
        if self.native_hub_directory is not None:
            return self._call_on_owner_loop(lambda: self._inspect_endpoint_hub(endpoint_id))
        return self._inspect_endpoint_hub(endpoint_id)

    def _inspect_endpoint_hub(self, endpoint_id: str) -> dict[str, Any]:
        hub = self.get_endpoint_hub(endpoint_id)
        if hub is None:
            return {
                "lifecycle_state": "missing",
                "transition_epoch": 0,
                "buffered_delivery_count": 0,
                "transport_backlog_count": 0,
                "buffered_text_bytes": 0,
                "buffer_overflowed": False,
                "oldest_buffered_seconds": 0.0,
                "last_error": "",
            }
        oldest_age = (
            max(0.0, time.monotonic() - hub.buffer[0].queued_at)
            if hub.buffer
            else 0.0
        )
        return {
            "lifecycle_state": hub.state,
            "transition_epoch": hub.transition_epoch,
            "provider_id": hub.provider_id,
            "physical_present": hub.physical_present,
            "transport_present": hub.transport_present,
            "published": hub.published,
            "publish_when_ready": hub.publish_when_ready,
            "buffered_delivery_count": len(hub.buffer),
            "transport_backlog_count": len(hub.transport_backlog),
            "buffered_text_bytes": hub.buffered_text_bytes,
            "buffer_overflowed": hub.overflowed,
            "oldest_buffered_seconds": oldest_age,
            "last_error": hub.last_error,
        }

    def bind_shutdown_owner_loop(self) -> None:
        """Keep native hub cleanup on its resident thread even before start."""
        if self.hub_lifecycle_factory is None and self.native_hub_directory is None:
            return
        loop = asyncio.get_running_loop()
        if self._loop is not None and self._loop is not loop:
            raise RuntimeError("channel shutdown must retain its owner event loop")
        self._loop = loop

    async def start_async(self) -> None:
        self._loop = asyncio.get_running_loop()
        self._started = True
        for endpoint in self.list_endpoints():
            starter = getattr(endpoint, "start_async", None)
            if callable(starter):
                await starter()

    async def stop_async(self) -> None:
        errors: list[str] = []
        endpoint_ids = {endpoint.endpoint.endpoint_id for endpoint in self.list_endpoints()}
        endpoint_ids.update(self._pending_endpoint_cleanup)
        endpoint_ids.update(self._replacement_tasks)
        for endpoint_id in sorted(endpoint_ids):
            try:
                self.withdraw_endpoint(endpoint_id)
                task = self._endpoint_removal_task(endpoint_id)
                done, _pending = await asyncio.wait({task}, timeout=5.0)
                if task not in done:
                    raise TimeoutError("endpoint shutdown exceeded 5s; cleanup remains owned")
                task.result()
            except (Exception, asyncio.CancelledError) as exc:
                if isinstance(exc, asyncio.CancelledError) and asyncio.current_task().cancelling():
                    raise
                errors.append(f"{endpoint_id}: {exception_report(exc)}")
        if errors:
            raise RuntimeError("channel endpoint shutdown failed: " + "; ".join(errors))
        self._started = False
        self._loop = None

    async def replace_endpoint_async(
        self,
        endpoint: ChannelEndpointBase,
        *,
        manage_transition: bool = True,
    ) -> None:
        endpoint_id = endpoint.endpoint.endpoint_id
        if endpoint_id in self._pending_endpoint_cleanup:
            raise RuntimeError("endpoint cleanup is pending; retry removal first")
        if endpoint_id in self._replacement_tasks or endpoint_id in self._removal_tasks:
            raise RuntimeError("endpoint lifecycle transition is pending")
        task = asyncio.create_task(self._replace_endpoint_once(endpoint, manage_transition=manage_transition))
        self._replacement_tasks[endpoint_id] = task
        cancelled = False
        try:
            while not task.done():
                try:
                    await asyncio.shield(task)
                except asyncio.CancelledError:
                    if task.cancelled():
                        break
                    cancelled = True
                except Exception:
                    break
            task.result()
            if cancelled:
                raise asyncio.CancelledError
        finally:
            if task.done() and self._replacement_tasks.get(endpoint_id) is task:
                self._replacement_tasks.pop(endpoint_id)

    async def _replace_endpoint_once(
        self, endpoint: ChannelEndpointBase, *, manage_transition: bool = True,
    ) -> None:
        cleanup = OwnedLifecycleStep(endpoint.stop_async)
        try:
            await self._replace_endpoint_impl(endpoint, manage_transition=manage_transition, cleanup=cleanup)
        except (Exception, asyncio.CancelledError) as exc:
            endpoint_id = endpoint.endpoint.endpoint_id
            if (self.get_endpoint(endpoint_id) is not endpoint
                    and not cleanup.completed and endpoint_id not in self._pending_endpoint_cleanup):
                self._pending_endpoint_cleanup[endpoint_id] = (endpoint, cleanup)
                try:
                    await self._cleanup_failed_endpoint(endpoint_id)
                except (Exception, asyncio.CancelledError) as cleanup_exc:
                    exc.add_note("Replacement preparation cleanup also failed:\n" + exception_report(cleanup_exc))
            raise

    async def _replace_endpoint_impl(
        self, endpoint: ChannelEndpointBase, *, cleanup: OwnedLifecycleStep,
        manage_transition: bool = True,
    ) -> None:
        old_endpoint = self.get_endpoint(endpoint.endpoint.endpoint_id)
        endpoint_id = endpoint.endpoint.endpoint_id
        if old_endpoint is endpoint:
            if self._started:
                self._queue_cached_control_catalog(endpoint)
            return
        hub = self._require_hub(endpoint_id)
        if not manage_transition and hub.state != EndpointHubState.TRANSITIONING:
            raise EndpointHubInvariantError(
                f"external endpoint replacement requires an active transition: {endpoint_id!r}"
            )
        owns_transition = manage_transition and hub.state != EndpointHubState.TRANSITIONING
        if owns_transition:
            self.begin_endpoint_transition(endpoint_id, provider_id=hub.provider_id)
        self._bind_endpoint_ready(endpoint)
        try:
            if old_endpoint is not None:
                preparation = endpoint.prepare_replacement(old_endpoint)
                if inspect.isawaitable(preparation):
                    await preparation
        except (Exception, asyncio.CancelledError) as exc:
            if owns_transition:
                hub.set_error(exception_report(exc))
                self._apply_hub_action(
                    hub,
                    EndpointHubAction.ROLLBACK_TRANSPORT
                    if old_endpoint is not None
                    else EndpointHubAction.TRANSITION_FAILED,
                )
                if hub.state == EndpointHubState.DRAINING:
                    self._flush_hub(hub)
            raise
        if not self._started:
            _transfer_endpoint_runtime_state(old_endpoint, endpoint)
            self.endpoint_registry.register(endpoint)
            self._apply_hub_action(hub, EndpointHubAction.REGISTER_TRANSPORT)
            if owns_transition:
                self.complete_endpoint_transition(endpoint_id)
            return

        if old_endpoint is not None:
            try:
                quiescence = old_endpoint.quiesce_delivery_async()
                if inspect.isawaitable(quiescence):
                    await quiescence
                await old_endpoint.stop_async()
            except (Exception, asyncio.CancelledError) as exc:
                if owns_transition:
                    self.fail_endpoint_transition(endpoint_id, exception_report(exc))
                raise
            self._stopped_endpoints[endpoint_id] = old_endpoint
            if hub.state == EndpointHubState.TRANSITIONING:
                # A transport may return scheduled-but-unconfirmed work to its
                # local outboxes while stopping. Pull it behind the same fence
                # before publishing the replacement so later arrivals cannot
                # overtake it.
                self._absorb_endpoint_outboxes(hub, old_endpoint)
                self._absorb_endpoint_transport_backlog(hub, old_endpoint)
        try:
            self._restore_endpoint_transport_backlog(hub, endpoint)
            await endpoint.start_async()
            validation = endpoint.validate_replacement_startup()
            if inspect.isawaitable(validation):
                await validation
        except (Exception, asyncio.CancelledError) as exc:
            self._pending_endpoint_cleanup[endpoint_id] = (endpoint, cleanup)
            try:
                await self._cleanup_failed_endpoint(endpoint_id)
            except (Exception, asyncio.CancelledError) as cleanup_exc:
                exc.add_note("Replacement transport cleanup also failed:\n" + exception_report(cleanup_exc))
                self.fail_endpoint_transition(endpoint_id, exception_report(exc))
                raise exc
            self._absorb_endpoint_transport_backlog(hub, endpoint)
            if old_endpoint is not None:
                self._restore_endpoint_transport_backlog(hub, old_endpoint)
                self._stopped_endpoints.pop(endpoint_id, None)
                try:
                    await old_endpoint.start_async()
                except (Exception, asyncio.CancelledError) as restore_exc:
                    self.fail_endpoint_transition(endpoint_id, exception_report(restore_exc))
                    raise
                self._bind_endpoint_ready(old_endpoint)
                self.endpoint_registry.register(old_endpoint)
                self._apply_hub_action(hub, EndpointHubAction.REGISTER_TRANSPORT)
            if owns_transition:
                if old_endpoint is not None:
                    self.complete_endpoint_transition(endpoint_id)
                    hub.set_error("replacement startup failed; restored previous transport:\n" + exception_report(exc))
                else:
                    self.fail_endpoint_transition(endpoint_id, exception_report(exc))
            raise
        _transfer_endpoint_runtime_state(old_endpoint, endpoint)
        self._stopped_endpoints.pop(endpoint_id, None)
        self.endpoint_registry.register(endpoint)
        self._apply_hub_action(hub, EndpointHubAction.REGISTER_TRANSPORT)
        self._queue_cached_control_catalog(endpoint)
        if owns_transition:
            self.complete_endpoint_transition(endpoint_id)

    def replace_endpoint(
        self,
        endpoint: ChannelEndpointBase,
        *,
        timeout_seconds: float = 10.0,
        manage_transition: bool = True,
    ) -> None:
        endpoint_id = endpoint.endpoint.endpoint_id
        if (endpoint_id in self._pending_endpoint_cleanup or endpoint_id in self._removal_tasks
                or endpoint_id in self._replacement_tasks):
            raise RuntimeError("endpoint lifecycle cleanup is pending")
        async def _replace() -> None:
            await self.replace_endpoint_async(endpoint, manage_transition=manage_transition)

        loop = self._loop
        if loop is not None and loop.is_running():
            try:
                running_loop = asyncio.get_running_loop()
            except RuntimeError:
                running_loop = None
            if running_loop is loop:
                raise RuntimeError("replace_endpoint cannot block its owner event loop; use replace_endpoint_async")
            future = asyncio.run_coroutine_threadsafe(_replace(), loop)
            future.result(timeout=timeout_seconds)
            return
        if not self._started:
            old_endpoint = self.get_endpoint(endpoint.endpoint.endpoint_id)
            if old_endpoint is endpoint:
                return
            hub = self._require_hub(endpoint.endpoint.endpoint_id)
            owns_transition = manage_transition and hub.state != EndpointHubState.TRANSITIONING
            if owns_transition:
                self.begin_endpoint_transition(endpoint.endpoint.endpoint_id)
            preparation = None
            try:
                if old_endpoint is not None:
                    preparation = endpoint.prepare_replacement(old_endpoint)
                    if inspect.isawaitable(preparation):
                        if inspect.iscoroutine(preparation):
                            preparation.close()
                            preparation = None
                        raise RuntimeError(
                            "async endpoint replacement preparation requires replace_endpoint_async"
                        )
                _transfer_endpoint_runtime_state(old_endpoint, endpoint)
                self.register_endpoint(endpoint)
                if owns_transition:
                    self.complete_endpoint_transition(endpoint.endpoint.endpoint_id)
            except (Exception, asyncio.CancelledError) as exc:
                if self.get_endpoint(endpoint_id) is not endpoint:
                    prepare_step = OwnedLifecycleStep(lambda: preparation) if inspect.isawaitable(preparation) else None
                    async def finish_candidate():
                        if prepare_step is not None:
                            try:
                                await prepare_step.run_async()
                            except (Exception, asyncio.CancelledError) as prepare_exc:
                                if (prepare_step.pending is not None or
                                        isinstance(prepare_exc, asyncio.CancelledError) and asyncio.current_task().cancelling()):
                                    raise
                        await endpoint.stop_async()
                    step = OwnedLifecycleStep(finish_candidate)
                    self._pending_endpoint_cleanup[endpoint_id] = (endpoint, step)
                    try:
                        step.run(self._loop)
                    except (Exception, asyncio.CancelledError) as cleanup_exc:
                        exc.add_note("Replacement cleanup remains owned:\n" + exception_report(cleanup_exc))
                    else:
                        self._absorb_endpoint_transport_backlog(hub, endpoint)
                        self._pending_endpoint_cleanup.pop(endpoint_id)
                    if owns_transition and old_endpoint is not None:
                        self.rollback_endpoint_transition(endpoint_id, attached=True)
                if owns_transition and (old_endpoint is None or self.get_endpoint(endpoint_id) is endpoint):
                    self.fail_endpoint_transition(endpoint_id, exception_report(exc))
                raise
            return
        asyncio.run(_replace())

    async def remove_endpoint_async(self, endpoint_id: str) -> bool:
        return await asyncio.shield(self._endpoint_removal_task(endpoint_id))

    def _endpoint_removal_task(self, endpoint_id: str) -> asyncio.Task:
        task = self._removal_tasks.get(endpoint_id)
        if task is not None and not task.done():
            return task
        task = asyncio.create_task(self._remove_endpoint_once(endpoint_id))
        self._removal_tasks[endpoint_id] = task
        def completed(done):
            # Observe a late failure, retain its endpoint, and let the next
            # removal retry. Successful removal releases only this task owner.
            if not done.cancelled() and done.exception() is None:
                if self._removal_tasks.get(endpoint_id) is done:
                    self._removal_tasks.pop(endpoint_id)
        task.add_done_callback(completed)
        return task

    async def _remove_endpoint_once(self, endpoint_id: str) -> bool:
        replacement = self._replacement_tasks.get(endpoint_id)
        if replacement is not None:
            try:
                await asyncio.shield(replacement)
            except (Exception, asyncio.CancelledError):
                if not replacement.done():
                    raise
        cleaned_candidate = endpoint_id in self._pending_endpoint_cleanup
        await self._cleanup_failed_endpoint(endpoint_id)
        endpoint = self.endpoint_registry.get(endpoint_id)
        if endpoint is None:
            return cleaned_candidate
        if self._stopped_endpoints.get(endpoint_id) is not endpoint:
            quiescence = endpoint.quiesce_delivery_async()
            if inspect.isawaitable(quiescence):
                await quiescence
            await endpoint.stop_async()
            self._stopped_endpoints[endpoint_id] = endpoint
        if self.endpoint_registry.get(endpoint_id) is not endpoint:
            raise RuntimeError("endpoint incarnation changed during cleanup")
        hub = self.endpoint_hubs.get(endpoint_id)
        if hub is not None:
            self._absorb_endpoint_transport_backlog(hub, endpoint)
            self._apply_hub_action(hub, EndpointHubAction.TRANSPORT_REMOVED)
        self.endpoint_registry.unregister(endpoint_id)
        self._stopped_endpoints.pop(endpoint_id, None)
        return True

    async def _cleanup_failed_endpoint(self, endpoint_id: str) -> None:
        pending = self._pending_endpoint_cleanup.get(endpoint_id)
        if pending is None:
            return
        endpoint, step = pending
        await step.run_async()
        hub = self.endpoint_hubs.get(endpoint_id)
        if hub is not None:
            self._absorb_endpoint_transport_backlog(hub, endpoint)
        self._pending_endpoint_cleanup.pop(endpoint_id)

    def owns_endpoint_transport(self, endpoint_id: str) -> bool:
        return (self.get_endpoint(endpoint_id) is not None
                or endpoint_id in self._pending_endpoint_cleanup
                or endpoint_id in self._replacement_tasks
                or (endpoint_id in self._removal_tasks and not self._removal_tasks[endpoint_id].done()))

    def remove_endpoint(self, endpoint_id: str, *, timeout_seconds: float = 10.0) -> bool:
        async def _remove() -> bool:
            return await self.remove_endpoint_async(endpoint_id)

        if (self.hub_lifecycle_factory is not None or self.native_hub_directory is not None) and not self._started:
            def remove_unstarted() -> bool | None:
                if (endpoint_id in self._pending_endpoint_cleanup
                        or endpoint_id in self._removal_tasks or endpoint_id in self._replacement_tasks):
                    return None
                return self._remove_unstarted_endpoint(endpoint_id)

            removed = self._call_on_owner_loop(remove_unstarted, timeout_seconds=timeout_seconds)
            if removed is not None:
                return removed
        loop = self._loop
        if loop is not None and loop.is_running():
            try:
                running_loop = asyncio.get_running_loop()
            except RuntimeError:
                running_loop = None
            if running_loop is loop:
                raise RuntimeError("remove_endpoint cannot block its owner event loop; use remove_endpoint_async")
            future = asyncio.run_coroutine_threadsafe(_remove(), loop)
            return bool(future.result(timeout=timeout_seconds))
        if (not self._started and endpoint_id not in self._pending_endpoint_cleanup
                and endpoint_id not in self._removal_tasks and endpoint_id not in self._replacement_tasks):
            return self._remove_unstarted_endpoint(endpoint_id)
        return bool(asyncio.run(_remove()))

    def _remove_unstarted_endpoint(self, endpoint_id: str) -> bool:
        endpoint = self.endpoint_registry.get(endpoint_id)
        removed = endpoint is not None
        hub = self.endpoint_hubs.get(endpoint_id)
        if removed and hub is not None:
            self._apply_hub_action(hub, EndpointHubAction.TRANSPORT_REMOVED)
        if removed:
            self.endpoint_registry.unregister(endpoint_id)
        return removed

    def get_endpoint(self, endpoint_id: str) -> ChannelEndpointBase | None:
        return self.endpoint_registry.get(endpoint_id)

    def list_endpoints(self) -> tuple[ChannelEndpointBase, ...]:
        return self.endpoint_registry.values()

    def resolve_output_destination(
        self,
        *,
        endpoint_id: str | None = None,
        reply_target: dict[str, Any] | None = None,
        current_binding: dict[str, Any] | None = None,
        allow_empty_target: bool = False,
    ) -> dict[str, Any]:
        """Resolve a destination; an explicitly cleared target may remain empty."""
        current = dict(current_binding or {})
        requested = str(endpoint_id or current.get("channel_id") or "").strip()
        if not requested:
            raise ValueError("No current channel destination. Supply out_channel_name from list_channel_endpoints.")
        endpoint = self.get_endpoint(requested)
        if endpoint is None:
            raise ValueError(f"Channel endpoint {requested!r} is unavailable; inspect list_channel_endpoints.")
        if reply_target is not None:
            target = dict(reply_target)
        elif requested == str(current.get("channel_id") or "") and current.get("reply_target"):
            target = dict(current["reply_target"])
        else:
            target = dict(endpoint.derive_default_reply_target() or {})
        if not target and not (allow_empty_target and reply_target is not None):
            raise ValueError(
                f"Channel endpoint {requested!r} has no unambiguous destination. "
                "Supply a known out_reply_target or create the task from the intended conversation."
            )
        channel_kind = str(getattr(endpoint.endpoint, "channel_kind", "") or "").lower()
        if target and channel_kind == "telegram" and not str(target.get("chat_id") or "").strip():
            raise ValueError(f"Telegram endpoint {requested!r} requires a chat_id in out_reply_target.")
        return {"channel_id": requested, "reply_target": target}

    async def send_message(self, endpoint_id: str, message: str) -> ChannelMessageReceipt:
        endpoint = self.get_endpoint(endpoint_id)
        if endpoint is None:
            raise ChannelDeliveryError(
                f"channel endpoint {endpoint_id!r} was not found",
                permanent=True,
                reason="channel_not_found",
            )
        if not endpoint.attached:
            raise ChannelDeliveryError(
                f"channel endpoint {endpoint_id!r} is detached",
                permanent=True,
                reason="channel_detached",
            )
        if not endpoint.enabled:
            raise ChannelDeliveryError(
                f"channel endpoint {endpoint_id!r} is disabled",
                permanent=True,
                reason="channel_disabled",
            )
        return await endpoint.send_message(message)

    def enable_endpoint(self, endpoint_id: str) -> bool:
        endpoint = self.get_endpoint(endpoint_id)
        if endpoint is None:
            return False
        endpoint.enable()
        self._queue_cached_control_catalog(endpoint)
        return True

    def disable_endpoint(self, endpoint_id: str) -> bool:
        endpoint = self.get_endpoint(endpoint_id)
        if endpoint is None:
            return False
        endpoint.disable()
        return True

    def attach_endpoint(self, endpoint_id: str) -> bool:
        endpoint = self.get_endpoint(endpoint_id)
        if endpoint is None:
            return False
        endpoint.attach()
        self._queue_cached_control_catalog(endpoint)
        return True

    def detach_endpoint(self, endpoint_id: str) -> bool:
        endpoint = self.get_endpoint(endpoint_id)
        if endpoint is None:
            return False
        endpoint.detach()
        return True

    def sync_endpoints(self) -> None:
        for endpoint in self.list_endpoints():
            endpoint_id = endpoint.endpoint.endpoint_id
            hub = self._require_hub(endpoint_id)
            for envelope in endpoint.poll():
                self.mailbox.put(self._source_event(self._compile_ingress(envelope)))
            if hub.state == EndpointHubState.TRANSITIONING:
                self._absorb_endpoint_outboxes(hub, endpoint)
                continue
            if hub.buffer:
                self._flush_hub(hub)
                if hub.buffer:
                    continue
            endpoint.flush_status_outbox()
            for event in endpoint.flush_attachment_outbox():
                self.mailbox.put(event)
            for event in endpoint.flush_stream_update_outbox():
                self.mailbox.put(event)
            for event in endpoint.flush_outbox():
                self.mailbox.put(event)

    def _compile_ingress(self, envelope: ChannelEnvelope) -> ChannelEnvelope:
        event = envelope.event
        if (self.control_candidate is not None and event.source_kind == SourceKind.CHANNEL
                and event.event_kind in {EventKind.USER_MESSAGE, EventKind.SLASH_COMMAND}):
            # This adapter owns the envelope, not the grammar. No tool result
            # or model output reaches this authenticated channel boundary.
            from pal.shared.payloads import extract_text_from_payload
            if self.control_candidate(extract_text_from_payload(event.payload),
                                      event.event_kind == EventKind.SLASH_COMMAND):
                if event.event_kind != EventKind.SLASH_COMMAND:
                    envelope = replace(envelope, event=replace(event, event_kind=EventKind.SLASH_COMMAND))
        return self.ingress_compiler.compile(envelope) if self.ingress_compiler is not None else envelope

    def emit(self, envelope: ChannelEnvelope) -> None:
        envelope = self._compile_ingress(envelope)
        if self._ingress_offer is not None and get_ident() == self._ingress_thread and not self.mailbox.has_pending():
            if self._user_ingress_offer is not None and envelope.event.event_kind == EventKind.USER_MESSAGE:
                if self._user_ingress_offer(envelope):
                    return
            else:
                event = self._source_event(envelope)
                if not self._ingress_offer(event):
                    self.mailbox.put(event)
                return
        self.mailbox.put(self._source_event(envelope))

    @staticmethod
    def _source_event(envelope: ChannelEnvelope) -> EventEnvelope:
        return EventEnvelope(
            event_kind=envelope.event.event_kind,
            source_kind=SourceKind.CHANNEL,
            payload=envelope,
            correlation_id=envelope.event.correlation_id or envelope.event.event_id,
        )

    @property
    def inbox(self) -> tuple[EventEnvelope, ...]:
        return self.mailbox.peek_all()

    def supports_stream_delivery(self, envelope: TurnDeliveryBinding) -> bool:
        endpoint = self.get_endpoint(envelope.endpoint.endpoint_id)
        if endpoint is None:
            return False
        supports = getattr(endpoint, "supports_stream_delivery", None)
        return bool(supports()) if callable(supports) else False

    def queue_reply(self, envelope: TurnDeliveryBinding, message: ChannelMessage | str) -> str:
        # Outbox acceptance is the turn-facing completion point; actual delivery
        # is handled later by flush_outbox and surfaced as channel diagnostics.
        endpoint_id = envelope.endpoint.endpoint_id
        endpoint = self.get_endpoint(endpoint_id)
        hub = self._delivery_hub(endpoint_id)
        if endpoint is not None and hub.state == EndpointHubState.ATTACHED:
            return endpoint.queue_reply(message, response_handle=envelope.response_handle)
        normalized = message if isinstance(message, ChannelMessage) else ChannelMessage(text=str(message or ""))
        reply_id = str(uuid4())
        item = QueuedReply(
            reply_id=reply_id,
            response_handle=envelope.response_handle,
            endpoint=envelope.endpoint,
            text=normalized.text,
            tag=normalized.tag,
            payload=dict(normalized.payload),
        )
        if hub.endpoint_id != endpoint_id:
            item = self._reroute_item(item, hub, original_endpoint_id=endpoint_id)
            hub.append("reply", reply_id, item)
            self._flush_hub(hub)
            self._notify_ready()
            return reply_id
        if hub.state == EndpointHubState.ATTACHED:
            self.outbox.append(item)
            self._notify_ready()
            return reply_id
        hub.append("reply", reply_id, item)
        self._notify_ready()
        return reply_id

    def queue_stream_update(self, envelope: TurnDeliveryBinding, update: ChannelStreamUpdate) -> str:
        endpoint_id = envelope.endpoint.endpoint_id
        endpoint = self.get_endpoint(endpoint_id)
        hub = self._delivery_hub(endpoint_id)
        if endpoint is not None and hub.state == EndpointHubState.ATTACHED:
            return endpoint.queue_stream_update(update, response_handle=envelope.response_handle)
        update_id = str(uuid4())
        item = QueuedStreamUpdate(
            update_id=update_id,
            response_handle=envelope.response_handle,
            endpoint=envelope.endpoint,
            update=update,
        )
        if hub.endpoint_id != endpoint_id:
            item = self._reroute_item(item, hub, original_endpoint_id=endpoint_id)
            hub.append("stream", update_id, item)
            self._flush_hub(hub)
            self._notify_ready()
            return update_id
        if hub.state == EndpointHubState.ATTACHED:
            self.stream_update_outbox.append(item)
            self._notify_ready()
            return update_id
        hub.append("stream", update_id, item)
        self._notify_ready()
        return update_id

    def queue_attachment(self, envelope: TurnDeliveryBinding, attachment: AttachmentSpec) -> str:
        endpoint_id = envelope.endpoint.endpoint_id
        endpoint = self.get_endpoint(endpoint_id)
        hub = self._delivery_hub(endpoint_id)
        if endpoint is not None and hub.state == EndpointHubState.ATTACHED:
            return endpoint.queue_attachment(attachment, response_handle=envelope.response_handle)
        attachment_id = str(uuid4())
        item = QueuedAttachment(
            attachment_id=attachment_id,
            response_handle=envelope.response_handle,
            endpoint=envelope.endpoint,
            attachment=attachment,
        )
        if hub.endpoint_id != endpoint_id:
            item = self._reroute_item(item, hub, original_endpoint_id=endpoint_id)
            hub.append("attachment", attachment_id, item)
            self._flush_hub(hub)
            self._notify_ready()
            return attachment_id
        if hub.state == EndpointHubState.ATTACHED:
            self.attachment_outbox.append(item)
            self._notify_ready()
            return attachment_id
        hub.append("attachment", attachment_id, item)
        self._notify_ready()
        return attachment_id

    def abort_stream(self, response_handle, *, reason: str = "interrupted") -> None:
        # Release channel-owned pending stream data before calling foreign
        # transport code. A failed notification cannot retain cancelled work;
        # an endpoint may enqueue terminal notifications for later retry.
        hub = self.endpoint_hubs.get(str(response_handle.endpoint_id or ""))
        if hub is not None and hub.buffer:
            hub.discard_streams(response_handle)
        if isinstance(self.stream_update_outbox, NativeFallbackQueue):
            self.stream_update_outbox.discard_streams(response_handle)
        else:
            remaining: deque[QueuedStreamUpdate] = deque()
            while self.stream_update_outbox:
                queued = self.stream_update_outbox.popleft()
                same_endpoint = queued.response_handle.endpoint_id == response_handle.endpoint_id
                same_target = queued.response_handle.reply_target == response_handle.reply_target
                if same_endpoint and same_target:
                    continue
                remaining.append(queued)
            self.stream_update_outbox = remaining
        for endpoint in self.list_endpoints():
            if endpoint.endpoint.endpoint_id == response_handle.endpoint_id:
                endpoint.abort_stream(response_handle, reason=reason)
                break

    def queue_status(
        self,
        envelope: TurnDeliveryBinding,
        kind: str,
        *,
        payload: dict[str, object] | None = None,
    ) -> str:
        endpoint_id = envelope.endpoint.endpoint_id
        endpoint = self.get_endpoint(endpoint_id)
        hub = self._delivery_hub(endpoint_id)
        if endpoint is not None and hub.state == EndpointHubState.ATTACHED:
            return endpoint.queue_status(
                kind,
                response_handle=envelope.response_handle,
                payload=dict(payload or {}),
            )
        status_id = str(uuid4())
        item = QueuedStatus(
            status_id=status_id,
            response_handle=envelope.response_handle,
            endpoint=envelope.endpoint,
            kind=str(kind),
            payload=dict(payload or {}),
        )
        if hub.endpoint_id != endpoint_id:
            item = self._reroute_item(item, hub, original_endpoint_id=endpoint_id)
            hub.append("status", status_id, item)
            self._flush_hub(hub)
            self._notify_ready()
            return status_id
        if hub.state == EndpointHubState.ATTACHED:
            self.status_outbox.append(item)
            self._notify_ready()
            return status_id
        hub.append("status", status_id, item)
        self._notify_ready()
        return status_id

    def queue_endpoint_status(
        self,
        endpoint_id: str,
        kind: str,
        *,
        payload: dict[str, object] | None = None,
        reply_target: dict[str, object] | None = None,
    ) -> str | None:
        if str(kind) == "control_catalog":
            self.control_catalog_payload = dict(payload or {})
        endpoint = self.get_endpoint(endpoint_id)
        if endpoint is None:
            if kind in {"typing_start", "typing_stop", "working_stop"}:
                logging.getLogger(__name__).warning("Dropped %s for missing endpoint %s (owner=%s)", kind, endpoint_id, (payload or {}).get("typing_owner", ""))
            return None
        target = dict(endpoint.derive_default_reply_target() if reply_target is None else reply_target)
        handle = endpoint.build_response_handle(reply_target=target)
        hub = self._require_hub(endpoint_id)
        if hub.state == EndpointHubState.ATTACHED:
            return endpoint.queue_status(kind, response_handle=handle, payload=dict(payload or {}))
        status_id = str(uuid4())
        item = QueuedStatus(
            status_id=status_id,
            response_handle=handle,
            endpoint=endpoint.endpoint,
            kind=str(kind),
            payload=dict(payload or {}),
        )
        hub.append("status", status_id, item)
        self._notify_ready()
        return status_id

    def flush_endpoint_status(self, endpoint_id: str) -> bool:
        endpoint = self.get_endpoint(endpoint_id)
        if endpoint is None:
            return False
        hub = self._require_hub(endpoint_id)
        if hub.state == EndpointHubState.ATTACHED:
            endpoint.flush_status_outbox()
        else:
            self._absorb_endpoint_outboxes(hub, endpoint)
        return True

    def _queue_cached_control_catalog(self, endpoint: ChannelEndpointBase) -> None:
        payload = self.control_catalog_payload
        if not payload or not endpoint.attached or not endpoint.enabled:
            return
        endpoint_id = endpoint.endpoint.endpoint_id
        handle = endpoint.build_response_handle(reply_target=endpoint.derive_default_reply_target())
        hub = self._require_hub(endpoint_id)
        if hub.state == EndpointHubState.ATTACHED:
            endpoint.queue_status("control_catalog", response_handle=handle, payload=dict(payload))
            return
        status_id = str(uuid4())
        hub.append(
            "status",
            status_id,
            QueuedStatus(
                status_id=status_id,
                response_handle=handle,
                endpoint=endpoint.endpoint,
                kind="control_catalog",
                payload=dict(payload),
            ),
        )

    def _absorb_endpoint_outboxes(
        self,
        hub: ChannelEndpointHub,
        endpoint: ChannelEndpointBase,
    ) -> None:
        # Match the legacy sync order for work that predates the reload fence.
        for item in tuple(endpoint.status_outbox):
            hub.append("status", item.status_id, item)
        endpoint.status_outbox.clear()
        for item in tuple(endpoint.attachment_outbox):
            hub.append("attachment", item.attachment_id, item)
        endpoint.attachment_outbox.clear()
        for item in tuple(endpoint.stream_update_outbox):
            hub.append("stream", item.update_id, item)
        endpoint.stream_update_outbox.clear()
        for item in tuple(endpoint.outbox):
            hub.append("reply", item.reply_id, item)
        endpoint.outbox.clear()

    @staticmethod
    def _absorb_endpoint_transport_backlog(
        hub: ChannelEndpointHub,
        endpoint: ChannelEndpointBase,
    ) -> None:
        pending = getattr(endpoint, "_unacknowledged_frames", None)
        if not isinstance(pending, deque):
            return
        hub.transport_backlog.extend(pending)
        pending.clear()

    @staticmethod
    def _restore_endpoint_transport_backlog(
        hub: ChannelEndpointHub,
        endpoint: ChannelEndpointBase,
    ) -> None:
        if not hub.transport_backlog:
            return
        acceptor = getattr(endpoint, "accept_transport_backlog", None)
        if callable(acceptor):
            accepted = acceptor(tuple(hub.transport_backlog))
            if accepted is None:
                hub.transport_backlog.clear()
                return
            accepted_count = max(
                0,
                min(int(accepted), len(hub.transport_backlog)),
            )
            for _ in range(accepted_count):
                hub.transport_backlog.popleft()
            return
        pending = getattr(endpoint, "_unacknowledged_frames", None)
        if not isinstance(pending, deque):
            return
        pending.extend(hub.transport_backlog)
        hub.transport_backlog.clear()

    def _flush_hub(self, hub: ChannelEndpointHub) -> None:
        if hub.state in {
            EndpointHubState.TRANSITIONING,
            EndpointHubState.DETACHED,
            EndpointHubState.DEGRADED,
            EndpointHubState.DISCOVERED,
        }:
            return
        endpoint = self.get_endpoint(hub.endpoint_id)
        if endpoint is None or not endpoint.attached or not endpoint.enabled:
            return
        self._restore_endpoint_transport_backlog(hub, endpoint)
        while hub.buffer:
            delivery = hub.claim_delivery()
            if delivery is None:
                return
            settled = False
            try:
                try:
                    confirmed = self._deliver_buffered(endpoint, delivery)
                except Exception as exc:
                    hub.set_error(exception_report(exc))
                    permanent = isinstance(exc, ChannelDeliveryError) and bool(
                        getattr(exc, "permanent", False)
                    )
                    if hub.endpoint_id == self.recovery_endpoint_id:
                        permanent = False
                    # Explicit retention preserves the original retry policy
                    # without releasing the head while the callback is live.
                    if hub.state == EndpointHubState.DRAINING and not permanent:
                        hub.settle_delivery(delivery, accepted=False)
                        settled = True
                        return
                    self._emit_delivery_failure(
                        hub,
                        delivery,
                        exc,
                        permanent=permanent,
                        expected_lifecycle=False,
                    )
                    hub.settle_delivery(delivery, accepted=permanent)
                    settled = True
                    if permanent:
                        continue
                    return
                hub.settle_delivery(delivery, accepted=True)
                settled = True
                hub.set_error("")
                if confirmed and delivery.delivery_kind != "status":
                    self.mailbox.put(
                        EventEnvelope(
                            event_kind=EventKind.REPLY_DELIVERED,
                            source_kind=SourceKind.CHANNEL,
                            payload={
                                "reply_id": delivery.delivery_id,
                                "delivery_kind": delivery.delivery_kind,
                                "endpoint_id": hub.endpoint_id,
                                "provider_id": hub.provider_id,
                                "transition_epoch": hub.transition_epoch,
                            },
                        )
                    )
            finally:
                if not settled:
                    hub.mark_unresolved_delivery()
        if self._replacement_delivery_ready(endpoint):
            if hub.state == EndpointHubState.DRAINING:
                self._apply_hub_action(hub, EndpointHubAction.DRAIN_COMPLETE)
            elif (
                hub.state == EndpointHubState.ATTACHED
                and hub.publish_when_ready
                and not hub.published
                and not hub.buffer
            ):
                self._apply_hub_action(hub, EndpointHubAction.REQUEST_PUBLISH)

    def _deliver_buffered(
        self,
        endpoint: ChannelEndpointBase,
        delivery: BufferedChannelDelivery,
    ) -> bool:
        item = delivery.item
        if endpoint.endpoint.endpoint_id == self.recovery_endpoint_id:
            sessions = getattr(endpoint, "sessions", None)
            if isinstance(sessions, dict) and len(sessions) == 1:
                session_id = str(next(iter(sessions)))
                item = replace(
                    item,
                    response_handle=endpoint.build_response_handle(
                        reply_target={"session_id": session_id, "request_id": ""}
                    ),
                    endpoint=endpoint.endpoint,
                )
        if isinstance(item, QueuedReply):
            prepared = endpoint.prepare_final_reply(item.response_handle, item.text)
            if prepared is None:
                return False
            endpoint.outbox.append(replace(item, endpoint=endpoint.endpoint, text=prepared))
            events = endpoint.flush_outbox()
            return self._accept_endpoint_flush_result(
                endpoint,
                delivery,
                endpoint.outbox,
                events,
            )
        if isinstance(item, QueuedStreamUpdate):
            endpoint.stream_update_outbox.append(replace(item, endpoint=endpoint.endpoint))
            events = endpoint.flush_stream_update_outbox()
            return self._accept_endpoint_flush_result(
                endpoint,
                delivery,
                endpoint.stream_update_outbox,
                events,
            )
        if isinstance(item, QueuedStatus):
            # Status is explicitly ephemeral and may be coalesced. Its legacy
            # endpoint contract has no retry acknowledgement surface.
            endpoint.send_status(item.response_handle, item.kind, dict(item.payload))
            return False
        endpoint.attachment_outbox.append(replace(item, endpoint=endpoint.endpoint))
        events = endpoint.flush_attachment_outbox()
        return self._accept_endpoint_flush_result(
            endpoint,
            delivery,
            endpoint.attachment_outbox,
            events,
        )

    def _accept_endpoint_flush_result(
        self,
        endpoint: ChannelEndpointBase,
        delivery: BufferedChannelDelivery,
        outbox: deque[Any],
        events: list[EventEnvelope],
    ) -> bool:
        retained = next(
            (
                item
                for item in outbox
                if _queued_delivery_id(item) == delivery.delivery_id
            ),
            None,
        )
        if retained is not None:
            outbox.remove(retained)
        failure = next(
            (
                event
                for event in events
                if event.event_kind == EventKind.REPLY_FAILED
                and str(event.payload.get("reply_id") or "") == delivery.delivery_id
            ),
            None,
        )
        for event in events:
            if str(event.payload.get("reply_id") or "") != delivery.delivery_id:
                self.mailbox.put(event)
        if failure is not None or retained is not None:
            payload = failure.payload if failure is not None else {}
            raise ChannelDeliveryError(
                str(payload.get("reason") or endpoint.last_delivery_error or "delivery deferred"),
                permanent=bool(payload.get("permanent", False)),
                reason=str(payload.get("reason_code") or "delivery_deferred"),
            )
        return any(
            event.event_kind == EventKind.REPLY_DELIVERED
            and str(event.payload.get("reply_id") or "") == delivery.delivery_id
            for event in events
        )

    @staticmethod
    def _replacement_delivery_ready(endpoint: ChannelEndpointBase) -> bool:
        checker = getattr(endpoint, "replacement_delivery_ready", None)
        if callable(checker):
            return bool(checker())
        if bool(getattr(endpoint, "_allow_single_session_rebind", False)):
            sessions = getattr(endpoint, "sessions", None)
            adopter = getattr(endpoint, "_adopt_single_replacement_session", None)
            if isinstance(sessions, dict) and len(sessions) == 1 and callable(adopter):
                adopter(next(iter(sessions)))
            return not bool(getattr(endpoint, "_allow_single_session_rebind", False))
        return True

    def _emit_delivery_failure(
        self,
        hub: ChannelEndpointHub,
        delivery: BufferedChannelDelivery,
        reason: Exception | str,
        *,
        permanent: bool,
        expected_lifecycle: bool,
    ) -> None:
        endpoint = self.get_endpoint(hub.endpoint_id)
        self.mailbox.put(
            EventEnvelope(
                event_kind=EventKind.REPLY_FAILED,
                source_kind=SourceKind.CHANNEL,
                payload={
                    "reply_id": delivery.delivery_id,
                    "delivery_kind": delivery.delivery_kind,
                    "endpoint_id": hub.endpoint_id,
                    "channel_kind": (
                        endpoint.endpoint.channel_kind if endpoint is not None else ""
                    ),
                    "provider_id": hub.provider_id,
                    "transition_epoch": hub.transition_epoch,
                    "reason": exception_report(reason) if isinstance(reason, Exception) else str(reason or "delivery_failed"),
                    "reason_code": getattr(reason, "reason", "delivery_failed"),
                    "permanent": permanent,
                    "transient": not permanent,
                    "expected_lifecycle": expected_lifecycle,
                },
            )
        )

    def flush_outbox(self) -> None:
        self.sync_endpoints()
        if self.stream_update_outbox:
            self.stream_update_outbox.clear()
        if self.status_outbox:
            self.status_outbox.clear()
        if self.attachment_outbox:
            if isinstance(self.attachment_outbox, NativeFallbackQueue):
                self.attachment_outbox.deliver_batch(self._report_unavailable_attachment)
            else:
                pending_attachments = list(self.attachment_outbox)
                self.attachment_outbox.clear()
                for item in pending_attachments:
                    self._report_unavailable_attachment(item)
        if not self.outbox:
            return
        if isinstance(self.outbox, NativeFallbackQueue):
            self.outbox.deliver_batch(self._attempt_fallback_reply, self._publish_fallback_outcome)
            return
        pending = list(self.outbox)
        self.outbox.clear()
        for item in pending:
            outcome = self._attempt_fallback_reply(item)
            if outcome.kind is FallbackReplyKind.RETRY:
                self.outbox.append(replace(item, attempts=item.attempts + 1))
            self._publish_fallback_outcome(item, outcome)

    def _report_unavailable_attachment(self, item: QueuedAttachment) -> None:
        self.mailbox.put(
            EventEnvelope(
                event_kind=EventKind.REPLY_FAILED,
                source_kind=SourceKind.CHANNEL,
                payload={
                    "reply_id": item.attachment_id,
                    "endpoint_id": item.endpoint.endpoint_id,
                    "channel_kind": item.endpoint.channel_kind,
                    "reason": "endpoint_unavailable",
                },
            )
        )

    def _attempt_fallback_reply(self, item: QueuedReply) -> FallbackReplyOutcome:
        # The provider callback returns only its actual delivery disposition.
        # Queue mutation and diagnostic publication follow its exact receipt.
        endpoint = self.get_endpoint(item.endpoint.endpoint_id)
        if endpoint is not None:
            endpoint.queue_reply(
                item.message,
                response_handle=item.response_handle,
                reply_id=item.reply_id,
            )
            return FallbackReplyOutcome(FallbackReplyKind.FORWARDED)
        adapter = self.adapter_registry.get(item.endpoint.channel_kind)
        if adapter is None:
            return FallbackReplyOutcome(FallbackReplyKind.RETRY, "adapter_unavailable")
        try:
            adapter.send(item.response_handle, item.text)
        except Exception as exc:
            reason = exception_report(exc)
            permanent = isinstance(exc, ChannelDeliveryError) and bool(
                getattr(exc, "permanent", False)
            )
            return FallbackReplyOutcome(
                FallbackReplyKind.PERMANENT_FAILURE if permanent else FallbackReplyKind.RETRY,
                reason,
            )
        return FallbackReplyOutcome(FallbackReplyKind.DELIVERED)

    def _publish_fallback_outcome(self, item: QueuedReply, outcome: FallbackReplyOutcome) -> None:
        if outcome.kind in {FallbackReplyKind.PERMANENT_FAILURE, FallbackReplyKind.RETRY}:
            self._report_outbox_failure_once(
                item, outcome.reason, permanent=outcome.kind is FallbackReplyKind.PERMANENT_FAILURE,
            )
            return
        if isinstance(self.outbox, NativeFallbackQueue):
            self.outbox.forget_failure(item.reply_id)
        else:
            self._reported_outbox_failures.pop(item.reply_id, None)
        if outcome.kind is FallbackReplyKind.DELIVERED:
            self.mailbox.put(
                EventEnvelope(
                    event_kind=EventKind.REPLY_DELIVERED,
                    source_kind=SourceKind.CHANNEL,
                    payload={"reply_id": item.reply_id, "endpoint_id": item.endpoint.endpoint_id},
                )
            )

    def _report_outbox_failure_once(
        self,
        item: QueuedReply,
        reason: str,
        *,
        permanent: bool = False,
    ) -> None:
        normalized_reason = str(reason or "delivery_failed")
        if isinstance(self.outbox, NativeFallbackQueue):
            if not self.outbox.observe_failure(
                item.reply_id, normalized_reason,
                observed_at=0.0 if permanent else time.monotonic(),
                interval=TRANSIENT_REPLY_FAILURE_REPORT_INTERVAL_SECONDS,
                permanent=permanent,
            ):
                return
        elif permanent:
            self._reported_outbox_failures.pop(item.reply_id, None)
        else:
            now = time.monotonic()
            previous = self._reported_outbox_failures.get(item.reply_id)
            if (
                previous is not None
                and previous[0] == normalized_reason
                and now - previous[1]
                < TRANSIENT_REPLY_FAILURE_REPORT_INTERVAL_SECONDS
            ):
                return
            self._reported_outbox_failures[item.reply_id] = (
                normalized_reason,
                now,
            )
        self.mailbox.put(
            EventEnvelope(
                event_kind=EventKind.REPLY_FAILED,
                source_kind=SourceKind.CHANNEL,
                payload={
                    "reply_id": item.reply_id,
                    "endpoint_id": item.endpoint.endpoint_id,
                    "channel_kind": item.endpoint.channel_kind,
                    "reason": normalized_reason,
                    "permanent": permanent,
                    "attempts": item.attempts + 1,
                },
            )
        )

    def _notify_ready(self) -> None:
        if self._reply_waiters:
            for event in self.mailbox.peek_all():
                if event.event_kind not in {EventKind.REPLY_DELIVERED, EventKind.REPLY_FAILED} or not isinstance(event.payload, dict):
                    continue
                future = self._reply_waiters.get(str(event.payload.get("reply_id") or ""))
                if future is not None and not future.done():
                    def resolve(waiter=future, delivered=event.event_kind == EventKind.REPLY_DELIVERED):
                        if not waiter.done():
                            waiter.set_result(delivered)
                    future.get_loop().call_soon_threadsafe(resolve)
        if self.on_ready is not None:
            self.on_ready()

    def _notify_endpoint_ready(self, endpoint_id: str) -> None:
        hub = self.endpoint_hubs.get(str(endpoint_id or ""))
        if hub is not None and (hub.state == EndpointHubState.DRAINING or hub.buffer or hub.transport_backlog) and hub.state in {
            EndpointHubState.ATTACHED,
            EndpointHubState.DRAINING,
        }:
            self._flush_hub(hub)
        self._notify_ready()


def _transfer_endpoint_runtime_state(
    old_endpoint: ChannelEndpointBase | None,
    new_endpoint: ChannelEndpointBase,
) -> None:
    """Move transport-neutral pending work at the endpoint swap boundary."""

    if old_endpoint is None or old_endpoint is new_endpoint:
        return

    state = old_endpoint.export_pending_state()
    new_endpoint.import_pending_state(state)
    old_endpoint.clear_pending_state()


def _queued_delivery_id(item: Any) -> str:
    return str(
        getattr(item, "reply_id", "")
        or getattr(item, "update_id", "")
        or getattr(item, "status_id", "")
        or getattr(item, "attachment_id", "")
    )
