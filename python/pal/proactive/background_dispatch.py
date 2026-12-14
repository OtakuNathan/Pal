"""The Proactive scheduler only owns occurrence admission and history."""
from __future__ import annotations

from dataclasses import dataclass
import time

from pal.core.events import EventHandler, EventSource
from pal.foundation import EventEnvelope
from pal.foundation.diagnostics import exception_reason
from pal.proactive.dispatch import dispatch_pending_run
from pal.proactive.runtime import ProactiveManager
from pal.proactive.repository import ProactiveRepositoryPort
from pal.shared import EventKind, SourceKind
from pal.shared.background_protocol import BACKGROUND_WORKFLOWS
from pal.shared.timers import TimerScopePort, TimerHandlePort


@dataclass
class BackgroundScheduleSource(EventSource):
    may_emit_user_input = False
    manager: ProactiveManager
    timers: TimerScopePort
    source_id: str = "proactive.background"
    timer: TimerHandlePort | None = None
    next_poll: float = 0.0

    def prepare(self, context) -> bool:
        from pal.control.runtime_contracts import CORE_CONTROL
        host = context.port_registry.optional(CORE_CONTROL)
        if host is not None and host.snapshot().memory_maintenance:
            self._arm_timer(None)
            return False
        try:
            self.manager.enqueue_due_triggers()
            pending = bool(self.manager.pending_triggers)
        except Exception as exc:
            # A failed admission preserves the due cursor. Retry from the
            # durable schedule without taking down the resident event pump.
            exception_reason(exc)
            self._arm_timer(2)
            return False
        now = time.monotonic()
        if pending and now >= self.next_poll:
            self.next_poll = now + 2
            return True
        delay = self.manager.seconds_until_next_due()
        if pending:
            poll = max(0.01, self.next_poll - now)
            delay = poll if delay is None else min(delay, poll)
        self._arm_timer(delay)
        return False

    def _arm_timer(self, delay: float | None) -> None:
        if self.timer is not None:
            self.timer.cancel()
            self.timer = None
        if delay is not None:
            async def wake():
                self.timer = None
                self.manager._notify_ready()
            self.timer = self.timers.schedule(max(0.01, delay), wake)

    def drain(self, context) -> list[EventEnvelope]:
        return [EventEnvelope(event_kind=EventKind.PROACTIVE_TRIGGER, source_kind=SourceKind.PROACTIVE, payload={})]

    def drain_bounded(self, context, *, limit: int) -> list[EventEnvelope]:
        return self.drain(context) if limit > 0 else []


@dataclass
class BackgroundScheduleHandler(EventHandler):
    repository: ProactiveRepositoryPort

    def can_handle(self, event_kind: str) -> bool:
        return event_kind == EventKind.PROACTIVE_TRIGGER

    async def handle(self, event: EventEnvelope, context) -> list[EventEnvelope]:
        backend = context.port_registry.optional(BACKGROUND_WORKFLOWS)
        if backend is None:
            return []

        def resolve_destination(channel_id, reply_target):
            channel = context.port_registry.get("channel:channel")
            if channel is None:
                raise ValueError("Channel runtime is unavailable")
            target = channel.resolve_output_destination(endpoint_id=channel_id, reply_target=reply_target)
            endpoint = channel.get_endpoint(channel_id)
            return {**target, "channel_kind": endpoint.endpoint.channel_kind}

        await dispatch_pending_run(self.repository, backend, resolve_destination)
        return []

    async def shutdown(self) -> None:
        # The Bunshin workflow is independent of this plugin generation.
        pass
