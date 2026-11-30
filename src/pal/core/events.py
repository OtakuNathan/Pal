from __future__ import annotations

from typing import Awaitable, Protocol, runtime_checkable

from pal.foundation import EventEnvelope


class EventSource(Protocol):
    source_id: str

    def prepare(self, context: "MainContext") -> bool:
        ...

    def drain(self, context: "MainContext") -> list[EventEnvelope]:
        ...


@runtime_checkable
class ClassifiedEventSource(EventSource, Protocol):
    """Optional user-input evidence for bounded source discovery.

    False promises that drained envelopes are never USER_MESSAGE.
    Unclassified plugin sources retain conservative user-priority semantics.
    """

    @property
    def may_emit_user_input(self) -> bool: ...


@runtime_checkable
class BoundedEventSource(EventSource, Protocol):
    """Optional source-side transfer capacity for the native event owner.

    A zero limit does not advance the source. Untransferred observations stay
    under their original producer authority, not in a second resident queue.
    Legacy plugin sources may still publish the original EventSource contract.
    """

    def drain_bounded(self, context: "MainContext", *, limit: int) -> list[EventEnvelope]: ...


class EventHandler(Protocol):
    def can_handle(self, event_kind: str) -> bool:
        ...

    def handle(self, event: EventEnvelope, context: "MainContext") -> list[EventEnvelope] | Awaitable[list[EventEnvelope] | None] | None:
        ...
