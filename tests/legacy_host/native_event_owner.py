"""Owner-local source/handler effects for the native event dispatch lane.

This object never wakes, schedules, or drives itself. A native scan supplies
capacity, and a native dispatch identifies one exact previously transferred
observation. Existing source and handler business code remains unchanged.
"""
from __future__ import annotations

from collections import deque
from collections.abc import Awaitable, Callable, Sequence
from dataclasses import dataclass
from inspect import isawaitable
from typing import Literal, Protocol, cast

from pal.control.contracts import ControlAction
from tests.legacy_host.dispatcher import EventDispatcher
from pal.core.events import BoundedEventSource, ClassifiedEventSource, EventSource
from pal.core.main_context import MainContext
from pal.foundation import EventEnvelope
from pal.shared import ChannelEnvelope, EventKind, SourceKind


OwnerEventKind = Literal["user", "control", "ordinary"]
OwnerDispatchDisposition = Literal["settled", "retry", "refused"]


@dataclass(frozen=True)
class OwnerEventReference:
    reference: str
    kind: OwnerEventKind


@dataclass(frozen=True)
class OwnerEventBatch:
    events: tuple[OwnerEventReference, ...]
    more: bool
    unscanned_users_possible: bool = False


@dataclass(frozen=True)
class OwnerDispatchResult:
    disposition: OwnerDispatchDisposition
    derived: OwnerEventBatch


@dataclass
class _OwnedEvent:
    envelope: EventEnvelope | ChannelEnvelope
    kind: OwnerEventKind
    admitted: bool
    prepared_user: ChannelEnvelope | None = None
    prepared: bool = False


def _kind(event: EventEnvelope | ChannelEnvelope) -> OwnerEventKind:
    if isinstance(event, ChannelEnvelope):
        if event.event.event_kind != EventKind.USER_MESSAGE:
            raise ValueError("direct channel envelope must contain a user event")
        return "user"
    if event.event_kind == EventKind.USER_MESSAGE:
        return "user"
    if event.event_kind in {EventKind.SLASH_COMMAND, EventKind.CONTROL_ACTION, EventKind.INTERACTION_RESULT}:
        return "control"
    return "ordinary"


_Ingress = tuple[str, str, bool, bool, bool]
_KIND_VALUES: tuple[OwnerEventKind, ...] = ("user", "control", "ordinary")


class _ReferencePort(Protocol):
    def classify(self, value: _Ingress) -> tuple[int, bool]: ...
    def allocate(self, value: _Ingress) -> tuple[int, int, bool]: ...


class _ReferenceModule(Protocol):
    OWNER_EVENT_REFS_ENABLED: int
    def OwnerEventRefs(self, version: int) -> _ReferencePort: ...


class NativeOwnerReferences:
    """The edge supplies provenance/type facts; native allocates the reference."""
    def __init__(self, module: object) -> None:
        port = cast(_ReferenceModule, module)
        if port.OWNER_EVENT_REFS_ENABLED != 1:
            raise RuntimeError("native owner-event reference allocator unavailable")
        self._port = port.OwnerEventRefs(1)

    @staticmethod
    def _descriptor(event: EventEnvelope | ChannelEnvelope) -> _Ingress:
        if isinstance(event, ChannelEnvelope):
            inner = event.event
            return str(inner.event_kind), str(inner.source_kind), True, inner.source_kind == SourceKind.CHANNEL, False
        if event.event_kind not in {EventKind.USER_MESSAGE, EventKind.SLASH_COMMAND,
                                    EventKind.INTERACTION_RESULT, EventKind.CONTROL_ACTION}:
            return str(event.event_kind), str(event.source_kind), False, False, False
        payload = event.payload
        channel = (isinstance(payload, ChannelEnvelope) and payload.event.event_kind == event.event_kind
                   and payload.event.source_kind == SourceKind.CHANNEL)
        return str(event.event_kind), str(event.source_kind), False, channel, isinstance(payload, ControlAction)

    def classify(self, event: EventEnvelope | ChannelEnvelope) -> tuple[OwnerEventKind, bool]:
        kind, admitted = self._port.classify(self._descriptor(event))
        if not 0 <= kind < len(_KIND_VALUES):
            raise RuntimeError("invalid native owner-event classification")
        return _KIND_VALUES[kind], admitted

    def allocate(self, event: EventEnvelope | ChannelEnvelope) -> tuple[OwnerEventReference, bool]:
        reference, kind, admitted = self._port.allocate(self._descriptor(event))
        if not reference or not 0 <= kind < len(_KIND_VALUES):
            raise RuntimeError("native owner-event references exhausted or invalid")
        return OwnerEventReference(str(reference), _KIND_VALUES[kind]), admitted


class NativeEventOwner:
    def __init__(self, context: MainContext, *,
                 prepare_user: Callable[[ChannelEnvelope], Awaitable[ChannelEnvelope | None]],
                 submit_user: Callable[[ChannelEnvelope], str | Awaitable[str]],
                 references: NativeOwnerReferences | None = None) -> None:
        self.context = context
        self.prepare_user = prepare_user
        self.submit_user = submit_user
        self.dispatcher = EventDispatcher()
        # Only the explicit portable effect-adapter fixtures omit native refs.
        self._references = references
        self._serial = 0
        self._owned: dict[str, _OwnedEvent] = {}
        # Only legacy unbounded source/derived batches need owner-local spill
        # storage. No spill item is admitted until a native scan supplies room.
        self._unoffered: deque[EventEnvelope | ChannelEnvelope] = deque()
        self._last_source: str | None = None

    def _is_user(self, event: EventEnvelope | ChannelEnvelope) -> bool:
        if self._references is None:
            return _kind(event) == "user"
        kind, admitted = self._references.classify(event)
        return admitted and kind == "user"

    def _reference(self, event: EventEnvelope | ChannelEnvelope) -> OwnerEventReference:
        if self._references is not None:
            value, admitted = self._references.allocate(event)
        else:
            self._serial += 1
            if self._serial >= 1 << 64:
                raise RuntimeError("native event references exhausted")
            value, admitted = OwnerEventReference(str(self._serial), _kind(event)), True
        self._owned[value.reference] = _OwnedEvent(event, value.kind, admitted)
        return value

    def register_event(self, event: EventEnvelope | ChannelEnvelope) -> OwnerEventReference:
        """Create a reference for a direct native ingress offer."""
        return self._reference(event)

    def _transfer(self, events: Sequence[EventEnvelope], capacity: int) -> tuple[OwnerEventReference, ...]:
        take = min(len(events), capacity)
        result = tuple(self._reference(event) for event in events[:take])
        self._unoffered.extend(events[take:])
        return result

    def scan(self, capacity: int) -> OwnerEventBatch:
        if capacity < 0:
            raise ValueError("native source capacity cannot be negative")
        if not capacity:
            return OwnerEventBatch((), True, True)
        result: list[OwnerEventReference] = []
        while self._unoffered and len(result) < capacity:
            result.append(self._reference(self._unoffered.popleft()))
        sources = self.context.event_source_registry.iter_sources()
        # Resume an incomplete traversal from the next registered source. A
        # perpetually ready producer cannot starve every later native source.
        if self._last_source is not None:
            offset = next((i + 1 for i, source in enumerate(sources)
                           if source.source_id == self._last_source), 0)
            sources = sources[offset:] + sources[:offset]
        more = False
        try:
            if len(result) == capacity:
                return OwnerEventBatch(tuple(result), True, self._users_possible(sources))
            for source in sources:
                self._last_source = source.source_id
                if not source.prepare(self.context):
                    continue
                room = capacity - len(result)
                if isinstance(source, BoundedEventSource):
                    drained = source.drain_bounded(self.context, limit=room)
                else:
                    drained = source.drain(self.context)
                if drained:
                    # Even a bounded producer can impose its own smaller batch;
                    # another native scan is needed to check the remaining tail.
                    more = True
                    result.extend(self._transfer(drained, room))
                if len(result) >= capacity:
                    return OwnerEventBatch(tuple(result), True, self._users_possible(sources))
            possible_users = (self._users_possible(sources) if more else
                              any(self._is_user(event) for event in self._unoffered))
        except BaseException:
            # No scan terminal crossed. Preserve already transferred source
            # observations for the next native offer instead of losing their
            # references when a later source fails.
            for item in reversed(result):
                self._unoffered.appendleft(self._owned.pop(item.reference).envelope)
            raise
        self._last_source = None
        return OwnerEventBatch(tuple(result), more or bool(self._unoffered), possible_users)

    def _users_possible(self, sources: Sequence[EventSource]) -> bool:
        # Full capacity alone does not imply possible users: otherwise even
        # one ordinary-only background source at capacity=1 can never admit.
        return (any(self._is_user(event) for event in self._unoffered)
                or any(source.prepare(self.context) for source in sources
                       if not isinstance(source, ClassifiedEventSource) or source.may_emit_user_input))

    async def dispatch(self, reference: str, capacity: int) -> OwnerDispatchResult:
        if capacity < 0:
            raise ValueError("native derived-event capacity cannot be negative")
        owned = self._owned.get(reference)
        empty = OwnerEventBatch((), bool(self._unoffered),
                                any(self._is_user(event) for event in self._unoffered))
        if owned is None:
            return OwnerDispatchResult("refused", empty)
        if not owned.admitted:
            del self._owned[reference]
            return OwnerDispatchResult("refused", empty)
        event = owned.envelope
        if owned.kind == "user":
            envelope = event if isinstance(event, ChannelEnvelope) else event.payload
            if not isinstance(envelope, ChannelEnvelope):
                del self._owned[reference]
                return OwnerDispatchResult("refused", empty)
            if not owned.prepared:
                # User activity, routing and content compilation belong to the
                # business owner. They execute once across native queue retry.
                try:
                    owned.prepared_user = await self.prepare_user(envelope)
                except BaseException:
                    del self._owned[reference]
                    raise
                owned.prepared = True
            if owned.prepared_user is None:
                del self._owned[reference]
                return OwnerDispatchResult("settled", empty)
            try:
                submitted = self.submit_user(owned.prepared_user)
                result = await submitted if isawaitable(submitted) else submitted
            except BaseException:
                del self._owned[reference]
                raise
            if result == "full":
                return OwnerDispatchResult("retry", empty)
            del self._owned[reference]
            return OwnerDispatchResult("settled" if result in {"queued", "duplicate"} else "refused", empty)
        # A business handler may have effects before returning. Do not retry a
        # partially executed event on a later transport failure.
        del self._owned[reference]
        derived = await self.dispatcher.dispatch_async(event, self.context)
        refs = self._transfer(derived, capacity)
        return OwnerDispatchResult("settled", OwnerEventBatch(refs, bool(self._unoffered),
            any(self._is_user(event) for event in self._unoffered)))

    def discard(self, reference: str) -> bool:
        return self._owned.pop(reference, None) is not None

    def release_unadmitted(self) -> int:
        count = len(self._owned) + len(self._unoffered)
        self._owned.clear()
        self._unoffered.clear()
        return count
