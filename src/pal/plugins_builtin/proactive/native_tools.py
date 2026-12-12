"""Read the installed scheduler's definitions and run ledger for one generation."""
from __future__ import annotations

from collections.abc import Callable
from pathlib import Path

from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.native_tool_facet import FacetApprovalPolicy, FacetToolSession
from pal.foundation import PalV2Database
from pal.plugins_builtin.native_service_guard import check_service_root
from pal.plugins_builtin.native_tool_support import FacetRegister, mount_native_tool_provider
from pal.proactive import (
    ProactiveIntrospectionProvider, ProactiveManager, ProactiveRepository,
)


_READS = ("inspect_proactive_status", "list_proactive_tasks", "read_proactive_task", "list_proactive_runs")


def register_service_native_tools(register: FacetRegister, runtime_root: Path,
                                  set_approval_policy: Callable[[FacetApprovalPolicy], None],
                                  *, enabling: bool = False) -> FacetToolSession:
    check_service_root(runtime_root, "proactive", enabling=enabling)
    owner = PalV2Database(runtime_root / "pal.sqlite3", read_only=True)
    try:
        repository = ProactiveRepository(owner=owner)
        manager = ProactiveManager(repository=repository)
        with owner.transaction():
            for row in repository.list_definitions():
                manager.hydrate(row.definition, next_due_at_utc=row.next_due_at_utc)
            repository.run_count()
        set_approval_policy(lambda descriptor, args, context: False)
        # A mounted reader alone cannot claim a working timer or dispatch port.
        provider = ProactiveIntrospectionProvider(manager, degraded=True, dispatch_available=False)
        session = mount_native_tool_provider(
            register, provider, module_id="proactive", lifecycle_scope=MODULE_TIER_DETACHABLE,
            detachable=True, actions=_READS,
        )
    except BaseException:
        owner.close()
        raise

    def close() -> None:
        try:
            if session.close is not None:
                session.close()
        finally:
            owner.close()

    return FacetToolSession(close=close, search_records=session.search_records)
