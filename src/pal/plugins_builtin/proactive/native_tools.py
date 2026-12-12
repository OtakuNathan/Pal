"""One scheduler generation. Only a published workflow binding enables admission."""
from __future__ import annotations

from collections.abc import Callable, Iterator
from contextlib import contextmanager
from contextvars import ContextVar
import json
import math
from pathlib import Path
from typing import Any

from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.native_tool_facet import FacetApprovalPolicy, FacetDeadline, FacetDestinations, FacetToolSession
from pal.foundation import PalV2Database
from pal.plugins_builtin.native_service_guard import check_service_root
from pal.plugins_builtin.native_tool_support import FacetRegister, mount_native_tool_provider
from pal.proactive.dispatch import dispatch_pending_run
from pal.shared.background_protocol import BACKGROUND_WORKFLOWS, BackgroundWorkflowPort
from pal.proactive import (
    ProactiveIntrospectionProvider, ProactiveManager, ProactiveRepository,
)


_READS = ("inspect_proactive_status", "list_proactive_tasks", "read_proactive_task", "list_proactive_runs")


def _destination(routes: FacetDestinations, channel: str, requested: dict[str, Any] | None) -> dict[str, Any]:
    matches = [row for row in routes if row[0] == channel]
    if len(matches) != 1:
        raise ValueError("Scheduled channel missing or ambiguous")
    _, kind, default, _ = matches[0]
    target = requested if requested is not None else json.loads(default)
    if not isinstance(target, dict) or not target:
        raise ValueError("Scheduled channel has no unambiguous destination")
    if kind == "telegram" and not str(target.get("chat_id") or "").strip():
        raise ValueError("Scheduled Telegram destination requires chat_id")
    return {"channel_id": channel, "channel_kind": kind, "reply_target": target}


def register_service_native_tools(register: FacetRegister, runtime_root: Path,
                                  set_approval_policy: Callable[[FacetApprovalPolicy], None],
                                  *, enabling: bool = False) -> FacetToolSession:
    check_service_root(runtime_root, "proactive", enabling=enabling)
    owner = PalV2Database(runtime_root / "pal.sqlite3", read_only=True)
    writer = PalV2Database(owner.db_path)
    available = ContextVar("workflow_binding", default=False)

    @contextmanager
    def bound() -> Iterator[None]:
        token = available.set(True)
        try:
            yield
        finally:
            available.reset(token)

    try:
        ledger = ProactiveRepository(owner=writer)
        repository = ProactiveRepository(owner=owner)
        manager = ProactiveManager(repository=repository)
        with owner.transaction():
            for row in repository.list_definitions():
                manager.hydrate(row.definition, next_due_at_utc=row.next_due_at_utc)
            repository.run_count()
        set_approval_policy(lambda descriptor, args, context: False)
        # A mounted reader alone cannot claim a working timer or dispatch port.
        provider = ProactiveIntrospectionProvider(manager, dispatch_available=available.get)

        async def wake(backend: BackgroundWorkflowPort, routes: FacetDestinations) -> int:
            # Re-read durable cursors when a staged generation becomes active.
            # Its predecessor may have committed while this reader was staged.
            scheduler = ProactiveManager(repository=ledger)
            for stored in ledger.list_definitions():
                scheduler.hydrate(stored.definition, next_due_at_utc=stored.next_due_at_utc)
            scheduler.enqueue_due_triggers()
            manager.schedule_engine = scheduler.schedule_engine
            manager.registered = scheduler.registered
            await dispatch_pending_run(ledger, backend, lambda name, target: _destination(routes, name, target))
            delay = scheduler.seconds_until_next_due()
            if ledger.pending_background_runs():
                delay = 2.0 if delay is None else min(delay, 2.0)
            return 0 if delay is None else min(2**31 - 1, max(10, math.ceil(delay * 1000)))

        session = mount_native_tool_provider(
            register, provider, module_id="proactive", lifecycle_scope=MODULE_TIER_DETACHABLE,
            detachable=True, actions=_READS,
        )
    except BaseException:
        writer.close()
        owner.close()
        raise

    def close() -> None:
        try:
            if session.close is not None:
                session.close()
        finally:
            try:
                writer.close()
            finally:
                owner.close()

    return FacetToolSession(close=close, search_records=session.search_records,
                            deadline=FacetDeadline(BACKGROUND_WORKFLOWS, wake, bound))
