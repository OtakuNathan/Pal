"""One scheduler generation. Only a published workflow binding enables admission."""
from __future__ import annotations

from collections.abc import Callable, Iterator, Mapping
from contextlib import ExitStack, contextmanager
from contextvars import ContextVar
from dataclasses import replace
import json
import math
from pathlib import Path
from typing import Any

from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.native_tool_facet import (
    FacetApprovalPolicy, FacetDeadline, FacetDestinations, FacetToolDescriptor,
    FacetToolHandler, FacetToolOutcome, FacetToolSession,
)
from pal.foundation import PalV2Database
from pal.plugins_builtin.native_service_guard import check_service_root
from pal.plugins_builtin.native_tool_support import FacetRegister, mount_native_tool_provider
from pal.proactive.dispatch import dispatch_pending_run
from pal.shared.background_protocol import BACKGROUND_WORKFLOWS, BackgroundWorkflowPort
from pal.shared.proactive_protocol import SILENT_ONCE_SCHEDULER
from pal.proactive import (
    ProactiveIntrospectionProvider, ProactiveManager, ProactiveRepository,
)


_READS = ("inspect_proactive_status", "list_proactive_tasks", "read_proactive_task", "list_proactive_runs")

_WRITES = ("upsert_proactive_task", "manage_proactive_task", "set_proactive_destination", "update_proactive_schedule")
_TurnRoutes = tuple[tuple[str, str, str, str], FacetDestinations]


def _resolve_turn(
    snapshot: _TurnRoutes | None, channel: str | None, requested: dict[str, object] | None, allow_empty: bool,
) -> tuple[str, dict[str, object]]:
    if snapshot is None:
        raise ValueError("No current channel destination")
    current, routes = snapshot
    name = channel or current[0]
    # Current conversation wins over that endpoint's default. An explicit
    # empty target clears the stored override without inheriting either.
    candidates = (current,) if name == current[0] else routes
    if allow_empty and requested == {}:
        if sum(row[0] == name for row in candidates) != 1:
            raise ValueError("Scheduled channel missing or ambiguous")
        return name, {}
    result = _destination(candidates, name, requested)
    return name, dict(result["reply_target"])


def _destination(routes: FacetDestinations, channel: str, requested: dict[str, Any] | None) -> dict[str, Any]:
    matches = [row for row in routes if row[0] == channel]
    if len(matches) != 1:
        raise ValueError("Scheduled channel missing or ambiguous")
    _, kind, default, scope = matches[0]
    default_target = json.loads(default) if default else {}
    if not isinstance(default_target, dict):
        raise ValueError("Scheduled channel has no unambiguous destination")
    target = default_target if requested is None else dict(requested)
    if not isinstance(target, dict) or not target:
        raise ValueError("Scheduled channel has no unambiguous destination")
    if kind == "telegram":
        if not str(target.get("chat_id") or "").strip():
            raise ValueError("Scheduled Telegram destination requires chat_id")
        # A partial Telegram target that names the endpoint's own bound
        # recipient is the same default destination. Complete it so native
        # task notices match the provider's canonical reply target.
        nonempty = [(key, value) for key, value in target.items() if value not in (None, "")]
        if requested is not None and default_target and all(
            key in default_target and str(default_target[key]) == str(value)
            for key, value in nonempty
        ):
            target = default_target
    result: dict[str, Any] = {"channel_id": channel, "channel_kind": kind, "reply_target": target}
    if scope:
        result["control_scope_key"] = scope
    return result


PAL_TOOL_FACET_API = 2


def register_service_native_tools(register: FacetRegister, runtime_root: Path,
                                  set_approval_policy: Callable[[FacetApprovalPolicy], None],
                                  *, enabling: bool = False) -> FacetToolSession:
    check_service_root(runtime_root, "proactive", enabling=enabling)
    resources = ExitStack()
    available = ContextVar("workflow_binding", default=False)

    @contextmanager
    def bound() -> Iterator[None]:
        token = available.set(True)
        try:
            yield
        finally:
            available.reset(token)

    try:
        owner = PalV2Database(runtime_root / "pal.sqlite3", read_only=True)
        resources.callback(owner.close)
        writer = PalV2Database(owner.db_path)
        resources.callback(writer.close)
        ledger = ProactiveRepository(owner=writer)
        repository = ProactiveRepository(owner=owner)

        def load(storage: ProactiveRepository) -> ProactiveManager:
            manager = ProactiveManager(repository=storage)
            for row in storage.list_definitions():
                manager.hydrate(row.definition, next_due_at_utc=row.next_due_at_utc)
            return manager

        with owner.transaction():
            manager = load(repository)
            repository.run_count()
        set_approval_policy(lambda descriptor, args, context: False)
        provider = ProactiveIntrospectionProvider(manager, dispatch_available=available.get)
        routes_for_call = ContextVar[_TurnRoutes | None]("proactive_turn_routes", default=None)
        editor = ProactiveIntrospectionProvider(
            ProactiveManager(repository=ledger),
            destination_resolver=lambda channel, target, clear: _resolve_turn(routes_for_call.get(), channel, target, clear),
        )

        def register_edit(descriptor: FacetToolDescriptor, handler: FacetToolHandler) -> None:
            def edit(args: dict[str, Any], context: dict[str, Any]) -> FacetToolOutcome:
                token = routes_for_call.set(context.get("turn_destinations"))
                try:
                    # The worker serializes edits. Re-read inside the write
                    # transaction so an old staged view cannot reset a cursor.
                    with writer.transaction():
                        editor.manager = load(ledger)
                        result = handler(args, context)
                    provider.manager = replace(editor.manager, repository=repository)
                    return result
                finally:
                    routes_for_call.reset(token)
            register(descriptor, edit)

        class SilentOnce:
            def ensure_silent_once(self, *, proactive_id: str, goal: str, method: str) -> str:
                with writer.transaction():
                    scheduler = load(ledger)
                    receipt = scheduler.ensure_silent_once(proactive_id=proactive_id, goal=goal, method=method)
                provider.manager = replace(scheduler, repository=repository)
                return receipt

        async def wake(backend: BackgroundWorkflowPort, routes: FacetDestinations) -> int:
            scheduler = load(ledger)
            scheduler.enqueue_due_triggers()
            provider.manager = replace(scheduler, repository=repository)
            await dispatch_pending_run(ledger, backend, lambda name, target: _destination(routes, name, target))
            delay = scheduler.seconds_until_next_due()
            if ledger.pending_background_runs():
                delay = 2.0 if delay is None else min(delay, 2.0)
            return 0 if delay is None else min(2**31 - 1, max(10, math.ceil(delay * 1000)))

        records: dict[str, Mapping[str, Any]] = {}
        for add, instance, actions in ((register, provider, _READS), (register_edit, editor, _WRITES)):
            session = mount_native_tool_provider(
                add, instance, module_id="proactive", lifecycle_scope=MODULE_TIER_DETACHABLE,
                detachable=True, actions=actions,
            )
            if session.close is not None:
                resources.callback(session.close)
            records.update(session.search_records)
        return FacetToolSession(close=resources.close, search_records=records,
                                deadline_port=(SILENT_ONCE_SCHEDULER, SilentOnce()),
                                deadline=FacetDeadline(BACKGROUND_WORKFLOWS, wake, bound, frozenset(_WRITES)))
    except BaseException:
        resources.close()
        raise
