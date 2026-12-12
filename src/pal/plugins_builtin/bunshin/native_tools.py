"""Public Bunshin queries for the resident's indirect tool registry.

Only the explicitly admitted resident mount owns a Manager. Evaluation
borrows its RPC endpoint. Role roots have their own provider.
"""
from __future__ import annotations

from collections.abc import Callable
import json
import os
from pathlib import Path
from typing import Any
import sqlite3

from pal.bunshin.capabilities import BunshinManagerProvider
from pal.bunshin.ipc import BunshinManagerClient, ROLE_GATEWAY_TOKEN_ENV
from pal.bunshin.workflow_capabilities import BunshinPublicProvider
from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.native_tool_facet import FacetApprovalPolicy, FacetToolSession
from pal.packages.uninstall import removal_record
from pal.plugins_builtin.native_tool_support import FacetRegister, NativeToolMountError, mount_native_tool_provider


QUERY_ALIASES = (
    "read_bunshin_catalog",
    "search_bunshin_tasks",
    "read_bunshin_task_status",
    "read_bunshin_task_result",
)


def _check_root(root: Path) -> None:
    if ROLE_GATEWAY_TOKEN_ENV in os.environ or os.path.lexists(root / "role_pack.json"):
        raise NativeToolMountError("bunshin: public tools cannot be mounted in a role")
    if removal_record(root, "bunshin"):
        raise NativeToolMountError("bunshin: plugin removal pending or complete")
    # Discovery must not initialize or modify the resident settings database.
    db = sqlite3.connect((root / "pal.sqlite3").absolute().as_uri() + "?mode=ro", uri=True)
    try:
        row = db.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='plugin.enabled:bunshin'").fetchone()
        if row and json.loads(row[0]) is not True:
            raise NativeToolMountError("bunshin: plugin disabled")
    finally:
        db.close()


def register_native_tools(
    register: FacetRegister,
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    _check_root(runtime_root)
    client = BunshinManagerClient(runtime_root, request_timeout_seconds=5.0)
    BunshinManagerProvider.validate_manager_health(client.health_sync(), native=True)
    return _mount_queries(register, runtime_root, client)


def _mount_queries(
    register: FacetRegister, runtime_root: Path, client: BunshinManagerClient,
    capture_delivery: Callable[[str], dict[str, Any]] | None = None,
) -> FacetToolSession:
    return mount_native_tool_provider(
        register,
        BunshinPublicProvider(runtime_root, manager_request=client.request_sync, capture_delivery=capture_delivery),
        module_id="bunshin",
        lifecycle_scope=MODULE_TIER_DETACHABLE,
        detachable=True,
        actions=QUERY_ALIASES,
        run_coroutines=True,
    )


def register_owned_native_tools(
    register: FacetRegister,
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
    capture_delivery: Callable[[str], dict[str, Any]],
) -> FacetToolSession:
    """Called only for the installed first-party declaration selected by bootstrap."""
    _check_root(runtime_root)
    owner = BunshinManagerProvider(
        runtime_root, runtime_db_path=runtime_root / "pal.sqlite3",
        native_model_service=True, exclusive_attachment=True,
    )
    owner.attach_manager()
    try:
        session = _mount_queries(register, runtime_root, owner.client, capture_delivery)
    except BaseException:
        owner.detach_manager()
        raise

    def close() -> None:
        try:
            if session.close is not None:
                session.close()
        finally:
            owner.detach_manager()

    return FacetToolSession(close=close, search_records=session.search_records)
