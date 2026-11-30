from __future__ import annotations

import asyncio
from collections import deque
from dataclasses import dataclass, field
from datetime import datetime, timezone
from typing import Any

from pal.control.contracts import ControlDelivery, ControlRoute
from pal.core.compaction_coordinator import CompactionTicket
from pal.core.turn_state import AgentTurnRuntimeState
from pal.core.scheduling import CoreScheduler
from pal.foundation import utc_now
from pal.shared.maintenance import MaintenanceToken


@dataclass
class PendingControlRequest:
    request_id: str
    request_kind: str
    control_scope_key: str
    route: ControlRoute
    created_at: str = field(default_factory=utc_now)
    expires_at: datetime = field(default_factory=lambda: datetime.now(timezone.utc))
    payload: dict[str, Any] = field(default_factory=dict)
    expired_delivery: ControlDelivery | None = None
    context_sensitive: bool = False
    executing: bool = False

    @property
    def expired(self) -> bool:
        return datetime.now(timezone.utc) >= self.expires_at


@dataclass
class ControlScopeState:
    pending_requests: dict[str, PendingControlRequest] = field(default_factory=dict)


@dataclass(frozen=True)
class CoreSnapshot:
    queued_events: int
    active_turns: int
    mode: str
    detached_modules: list[str]
    scheduler: dict = field(default_factory=dict)


@dataclass
class CoreRuntimeState(AgentTurnRuntimeState):
    scheduler: CoreScheduler = field(default_factory=CoreScheduler)
    active_turns: dict[str, Any] = field(default_factory=dict)
    completed_turns: dict[str, Any] = field(default_factory=dict)
    turn_tasks: dict[str, Any] = field(default_factory=dict)
    turn_scopes: dict[str, str] = field(default_factory=dict)
    control_scopes: dict[str, ControlScopeState] = field(default_factory=dict)
    active_turn_id: str | None = None
    btw_turn_id: str | None = None
    pending_channel_turns: deque[Any] = field(default_factory=deque)
    channel_turn_transition_lock: asyncio.Lock = field(default_factory=asyncio.Lock)
    resident_interrupt_lock: asyncio.Lock = field(default_factory=asyncio.Lock)
    resident_interrupting_turn_id: str | None = None
    resident_interrupt_task: asyncio.Task[bool] | None = None
    memory_ingress_reservations: int = 0
    memory_control_reservations: int = 0
    memory_maintenance_component: str = "maintenance"
    memory_maintenance_token: MaintenanceToken | None = None
    memory_maintenance_changed: asyncio.Event = field(default_factory=asyncio.Event)
    resident_drained_event: asyncio.Event = field(default_factory=asyncio.Event)
    resident_execution_lifetime_id: str = "pal:resident"
    prompt_log_enabled: bool = False
    mode: str = "default"
    compaction_user_turn_count: int = 0
    compaction_tickets: dict[str, CompactionTicket] = field(default_factory=dict)
    detached_modules: set[str] = field(default_factory=set)
    diagnostics: list[dict[str, Any]] = field(default_factory=list)

    @property
    def resident_quiescing(self) -> bool:
        return any(name == "quiescing" or name.startswith("quiescing:")
                   for name in self.scheduler.state.barriers)

    @resident_quiescing.setter
    def resident_quiescing(self, enabled: bool) -> None:
        self.scheduler.set_barrier("quiescing", enabled)

    @property
    def memory_maintenance(self) -> bool:
        return "memory_maintenance" in self.scheduler.state.barriers

    @memory_maintenance.setter
    def memory_maintenance(self, enabled: bool) -> None:
        self.scheduler.set_barrier("memory_maintenance", enabled)

    def __post_init__(self) -> None:
        if self.active_turn_id is None:
            self.resident_drained_event.set()
