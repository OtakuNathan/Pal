"""Public Bunshin tools for the resident. Only the owner may submit workflows.

Only the explicitly admitted resident mount owns a Manager. Evaluation
borrows its RPC endpoint. Role roots have their own provider.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import replace
import json
import os
from pathlib import Path
from typing import Any
import sqlite3

from pal.bunshin.capabilities import BunshinManagerProvider
from pal.bunshin.ipc import BunshinManagerClient, ROLE_GATEWAY_TOKEN_ENV
from pal.bunshin.workflow_capabilities import BunshinPublicProvider, _public_result
from pal.execution.contracts import CapabilityResult
from pal.execution.tool_facade import EffectOutcome, EffectReceipt
from pal.shared import RuntimeStatus
from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.native_tool_facet import FacetApprovalPolicy, FacetToolSession
from pal.packages.uninstall import removal_record
from pal.plugins_builtin.bunshin.native_events import NativeTaskEvents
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
    return _mount_tools(register, runtime_root, client)


def _submit_workflow(client: BunshinManagerClient, request: dict[str, Any]) -> CapabilityResult:
    # Manager.start_workflow sets its own wake event before replying. A second
    # RPC cannot establish creation and must never decide whether to resubmit.
    effect = EffectOutcome.UNKNOWN
    try:
        result = client.request_sync("start_workflow", request)
        if result.get("status") != "created" or not all(
            isinstance(result.get(key), str) and result[key].strip() for key in ("workflow_id", "task_id")
        ):
            raise ValueError("invalid workflow receipt")
        effect = EffectOutcome.APPLIED
        public = {key: result[key] for key in (
            "status", "task_name", "state", "result_recipient", "role_endpoints", "next_action",
        ) if key in result}
        return replace(_public_result("bunshin workflow created", public), effect_receipt=EffectReceipt(outcome=effect))
    except Exception as exc:
        message = ("Workflow created but result rendering failed." if effect is EffectOutcome.APPLIED else
                   "Workflow submission could not be confirmed.")
        message += " Check search_bunshin_tasks and read_bunshin_task_status before retrying."
        return CapabilityResult(
            status=RuntimeStatus.ERROR, text=message, llm_text=message,
            structured={"error_type": type(exc).__name__, "retry": "reconcile_first"},
            effect_receipt=EffectReceipt(outcome=effect),
        )


def _manager_custody(result: CapabilityResult) -> None:
    # The durable Manager owns creation independently of conversation delivery.
    # There is no reversible reservation and no cancellation on an L1 abort.
    receipt = result.effect_receipt
    if receipt is None or receipt.outcome not in {EffectOutcome.NOT_STARTED, EffectOutcome.UNKNOWN, EffectOutcome.APPLIED}:
        raise NativeToolMountError("missing Manager submission receipt")
    if result.status == RuntimeStatus.OK and receipt.outcome is not EffectOutcome.APPLIED:
        raise NativeToolMountError("unconfirmed workflow creation")


def _mount_tools(
    register: FacetRegister, runtime_root: Path, client: BunshinManagerClient,
    capture_delivery: Callable[[str], dict[str, Any]] | None = None,
) -> FacetToolSession:
    provider = BunshinPublicProvider(runtime_root, manager_request=client.request_sync, capture_delivery=capture_delivery)
    actions: tuple[str, ...] = QUERY_ALIASES
    custody = {}
    if capture_delivery is not None:
        provider.submit_workflow = lambda request: _submit_workflow(client, request)
        actions = (*actions, "start_bunshin_workflow")
        custody["start_bunshin_workflow"] = _manager_custody
    return mount_native_tool_provider(
        register,
        provider,
        module_id="bunshin",
        lifecycle_scope=MODULE_TIER_DETACHABLE,
        detachable=True,
        actions=actions, custody=custody,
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
        session = _mount_tools(register, runtime_root, owner.client, capture_delivery)
        events = NativeTaskEvents(owner)
    except BaseException:
        owner.detach_manager()
        raise

    def close() -> None:
        try:
            if session.close is not None:
                session.close()
        finally:
            try:
                owner.detach_manager()
            finally:
                events.close()

    return FacetToolSession(close=close, search_records=session.search_records, events=events.port)
