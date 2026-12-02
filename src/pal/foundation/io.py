from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Callable
from uuid import uuid4

from pal.foundation.persistence import utc_now


class _DeferredPayload:
    """Ordinary envelopes shadow this non-data descriptor with their payload."""

    def __get__(self, event: EventEnvelope | None, owner: type) -> Any:
        if event is None:
            raise AttributeError("payload")
        state = vars(event)
        read = state.get("_read_payload")
        if read is None:
            return state["payload"]
        value = state.setdefault("payload", read())
        state.pop("_read_payload", None)
        return value


@dataclass(frozen=True)
class EventEnvelope:
    event_kind: str
    source_kind: str
    payload: Any = _DeferredPayload()
    correlation_id: str | None = None
    created_at: str = field(default_factory=utc_now)
    event_id: str = field(default_factory=lambda: str(uuid4()))

    @classmethod
    def from_payload_reader(cls, event_kind: str, source_kind: str, read: Callable[[], Any],
                            correlation_id: str | None, created_at: str, event_id: str) -> EventEnvelope:
        event = cls(event_kind, source_kind, None, correlation_id, created_at, event_id)
        object.__setattr__(event, "_read_payload", read)
        object.__delattr__(event, "payload")
        return event

    def __getstate__(self) -> dict[str, Any]:
        # Copy/pickle the public event even when its owner is process-local.
        payload = self.payload
        return {**vars(self), "payload": payload}
