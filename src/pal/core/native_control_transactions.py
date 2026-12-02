"""Resident-exclusive business transactions over exact FF control claims."""
from __future__ import annotations

import asyncio
from collections.abc import Awaitable, Callable
from dataclasses import dataclass
import time
from typing import Any, TypeVar

from pal.control.runtime_contracts import ControlBusyError
from pal.core.core_events import MEMORY_SLEEP
from pal.core.main_context import MainContext
from pal.core.native_bridge import NativeResidentBridge
from pal.core.native_control_admission import NativeControlLease
from pal.core.turn_executor import TurnExecutor
from pal.llm.compaction_engine import CompactionRunResult
from pal.memory.contracts import MEMORY
from pal.shared.maintenance import MaintenanceToken, owns_maintenance

T = TypeVar("T")


@dataclass
class _Maintenance:
    token: MaintenanceToken
    lease: NativeControlLease
    component: str = "maintenance"


class NativeContextChange:
    """One claimed native context lease, with owner-local commit guards."""

    def __init__(self, transactions: NativeControlTransactions, lease: NativeControlLease,
                 trigger: str, deadline_seconds: float) -> None:
        self.transactions = transactions
        self.lease = lease
        self.trigger = trigger
        self.deadline = time.monotonic() + deadline_seconds
        self.cancelled = False
        self.closed = False
        self._lock = asyncio.Lock()
        self._close_task: asyncio.Task[None] | None = None

    def current(self) -> bool:
        return (not self.cancelled and not self.closed and time.monotonic() <= self.deadline
                and self.transactions._context_change is self
                and self.transactions.is_current(self.lease))

    async def commit(self, operation: Callable[[], None], *, guard: Callable[[], bool]) -> None:
        async with self._lock:
            if not self.current() or not guard():
                raise ValueError("The context change was cancelled or its configuration changed.")
            operation()

    async def compact(
        self, *, preferred_endpoint_id: str | None = None, target_input_budget: int = 0,
        reserved_output_tokens: int = 0, guard: Callable[[], bool] | None = None,
        max_attempts: int | None = None, replay_guard: Callable[[], bool] | None = None,
        force_semantic: bool = False, keepalive_compact_epoch: str = "",
    ) -> CompactionRunResult:
        async with self._lock:
            def eligible() -> bool:
                return self.current() and (guard is None or guard())
            if not eligible():
                return CompactionRunResult(status="ticket_cancelled")
            owner = self.transactions
            await owner.notify("core.context_change.started", {"trigger": self.trigger})
            return await owner.executor.compaction.run(
                owner.context.require_port(MEMORY),
                target_input_budget=target_input_budget, reserved_output_tokens=reserved_output_tokens,
                preferred_endpoint_id=preferred_endpoint_id, max_attempts=max_attempts,
                replay_guard=replay_guard, commit_guard=eligible,
                force_semantic=force_semantic, keepalive_compact_epoch=keepalive_compact_epoch,
            )

    def cancel(self, reason: str) -> None:
        self.cancelled = True
        self.transactions.context.require_port(MEMORY).cancel_active_compaction(reason=reason)

    async def close(self) -> None:
        if self._close_task is None:
            self._close_task = asyncio.create_task(self._close(), name=f"native.context.close:{self.lease.reference}")
        await asyncio.shield(self._close_task)

    async def _close(self) -> None:
        async with self._lock:
            if self.closed:
                return
            if not await self.transactions.bridge.controls.release(self.lease):
                raise RuntimeError("native context lease was not current at release")
            self.closed = True
            if self.transactions._context_change is self:
                self.transactions._context_change = None


class NativeControlTransactions:
    """Business operations use native claims, not a Python resident lock.

    Context deadlines and commit guards express the domain's validity policy;
    expiry does not release the FF hold underneath an in-flight installation.
    Memory and configuration mutation remain on the owning service loop.
    """

    def __init__(self, bridge: NativeResidentBridge, context: MainContext, executor: TurnExecutor,
                 notify: Callable[[str, dict[str, Any]], Awaitable[dict[str, str]]]) -> None:
        self.bridge = bridge
        self.context = context
        self.executor = executor
        self.notify = notify
        self._context_change: NativeContextChange | None = None
        self._maintenance: _Maintenance | None = None
        self._maintenance_releases: dict[NativeControlLease, asyncio.Task[bool]] = {}
        self._changed = asyncio.Event()
        self._last_view = self.bridge.view_change_key()
        self._unsubscribe = bridge.subscribe_view(self._observe)

    def _observe(self) -> None:
        view = self.bridge.view_change_key()
        if view != self._last_view:
            self._last_view = view
            self._changed.set()

    def is_current(self, lease: NativeControlLease) -> bool:
        return bool(self.bridge.snapshot()["control_hold"] == {"reference": lease.reference, "kind": lease.kind})

    async def idle_operation(self, operation: Callable[[], T]) -> T:
        decision = await self.bridge.controls.claim("idle_operation")
        if decision.lease is None:
            raise ControlBusyError(f"Pal is busy; retry when idle ({decision.reason})")
        try:
            return operation()
        finally:
            if not await asyncio.shield(self.bridge.controls.release(decision.lease)):
                raise RuntimeError("native idle operation lost its exclusive lease")

    async def begin_context_change(
        self, trigger: str, *, claim: Callable[[], None] | None = None,
        max_attempts: int | None = None,
    ) -> NativeContextChange:
        if not trigger.strip():
            raise ValueError("context change trigger is required")
        deadline = self.executor.compaction.deadline_seconds(max_attempts=max_attempts)
        decision = await self.bridge.controls.claim("context_change")
        if decision.lease is None:
            raise ControlBusyError(decision.reason)
        try:
            if claim is not None:
                claim()
            change = NativeContextChange(self, decision.lease, trigger, deadline)
            self._context_change = change
            return change
        except BaseException:
            await asyncio.shield(self.bridge.controls.release(decision.lease))
            raise

    async def cancel_context_change(self, *, reason: str) -> None:
        if self._context_change is not None:
            self._context_change.cancel(reason)

    async def try_enter_memory_maintenance_async(self) -> MaintenanceToken | None:
        self._changed.clear()
        decision = await self.bridge.controls.claim("memory_maintenance")
        if decision.lease is None:
            return None
        token = MaintenanceToken()
        self._maintenance = _Maintenance(token, decision.lease)
        return token

    async def wait_for_memory_maintenance_async(self) -> None:
        await self._changed.wait()

    @property
    def maintenance_token(self) -> MaintenanceToken | None:
        return self._maintenance.token if self._maintenance is not None else None

    @property
    def maintenance_component(self) -> str:
        return self._maintenance.component if self._maintenance is not None else ""

    def begin_memory_sleep(self, token: MaintenanceToken, *, component: str = "maintenance") -> None:
        held = self._maintenance
        if held is None or not owns_maintenance(held.token, token) or not self.is_current(held.lease):
            raise RuntimeError("memory sleep requires the current maintenance owner")
        held.component = component
        self.context.core_event_bus.emit(MEMORY_SLEEP, {
            "subsystem": "memory", "component": component, "sleeping": True,
        })

    async def leave_memory_maintenance_async(self, token: MaintenanceToken) -> bool:
        held = self._maintenance
        if held is None or not owns_maintenance(held.token, token):
            return False
        task = self._maintenance_releases.get(held.lease)
        if task is None:
            task = asyncio.create_task(self._leave(held), name="native.memory.wake")
            self._maintenance_releases[held.lease] = task
        return await asyncio.shield(task)

    async def _leave(self, held: _Maintenance) -> bool:
        try:
            if not self.is_current(held.lease):
                return False
            # Finish owner-local sleep notification before native release can
            # admit a new turn or a successor maintenance holder.
            self.context.core_event_bus.emit(MEMORY_SLEEP, {
                "subsystem": "memory", "component": held.component, "sleeping": False,
            })
            if not await self.bridge.controls.release(held.lease):
                return False
            if self._maintenance is held:
                self._maintenance = None
                self._changed.set()
            return True
        finally:
            self._maintenance_releases.pop(held.lease, None)

    async def close(self) -> None:
        self._unsubscribe()
        if self._context_change is not None:
            self._context_change.cancel("process_shutdown")
            await self._context_change.close()
        if self._maintenance_releases:
            await asyncio.gather(*tuple(self._maintenance_releases.values()))
        if self._maintenance is not None:
            raise RuntimeError("memory maintenance owner must quiesce before resident shutdown")
