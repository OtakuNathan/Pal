"""Public Bunshin tools for the resident. Only the owner may submit workflows.

Only the explicitly admitted resident mount owns a Manager. Evaluation
borrows its RPC endpoint. Role roots have their own provider.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import replace
from pathlib import Path
from typing import Any, Protocol

from pal.bunshin.capabilities import BunshinManagerProvider
from pal.bunshin.ipc import BunshinManagerClient, BunshinManagerRpcError
from pal.bunshin.workflow_operations import TASK_DELIVERY_REPLAY_FAILED, WORKFLOW_REQUEST_REJECTED
from pal.shared.diagnostics import diagnostic_reason
from pal.bunshin.workflow_queries import ManagerWorkflowQueries
from pal.bunshin.workflow_capabilities import BunshinPublicProvider, _public_result, workflow_created_result
from pal.execution.contracts import CapabilityResult
from pal.execution.tool_facade import EffectOutcome, EffectReceipt
from pal.shared import RuntimeStatus
from pal.shared.background_protocol import BACKGROUND_WORKFLOWS
from pal.foundation.manager_process import manager_exit
from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.native_tool_facet import FacetApprovalPolicy, FacetToolSession
from pal.plugins_builtin.native_service_guard import check_service_root
from pal.plugins_builtin.bunshin.native_events import NativeTaskEvents
from pal.plugins_builtin.native_tool_support import FacetRegister, NativeToolMountError, mount_native_tool_provider


QUERY_ALIASES = (
    "read_bunshin_catalog",
    "search_bunshin_tasks",
    "read_bunshin_task_status",
    "read_bunshin_task_result",
)


PAL_TOOL_FACET_API = 3


def register_native_tools(
    register: FacetRegister,
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    check_service_root(runtime_root, "bunshin")
    client = BunshinManagerClient(runtime_root, request_timeout_seconds=5.0)
    BunshinManagerProvider.validate_manager_health(client.health_sync(), native=True)
    return _mount_tools(register, runtime_root, client)


def _confirmed_rejection(exc: Exception) -> CapabilityResult | None:
    if not isinstance(exc, BunshinManagerRpcError) or exc.kind != WORKFLOW_REQUEST_REJECTED:
        return None
    # The RPC exception string includes a private remote diagnostic. Only the
    # explicitly typed, public pre-acceptance reason may cross this boundary.
    reason = exc.payload.get("message")
    message = diagnostic_reason(reason, limit=512) if isinstance(reason, str) else ""
    message = message or "Manager rejected the workflow request before accepting it."
    return CapabilityResult(
        status=RuntimeStatus.INVALID, text=message, llm_text=message,
        recovery_hint="Check the selected task with search_bunshin_tasks and correct the reported request before resubmitting.",
        structured={"kind": "rejected", "error_code": WORKFLOW_REQUEST_REJECTED, "retry": "correct_input"},
        effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED),
    )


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
        return replace(workflow_created_result(public), effect_receipt=EffectReceipt(outcome=effect))
    except Exception as exc:
        if effect is EffectOutcome.UNKNOWN and (rejection := _confirmed_rejection(exc)) is not None:
            return rejection
        message = ("Workflow created but result rendering failed." if effect is EffectOutcome.APPLIED else
                   "Workflow submission could not be confirmed.")
        advice = ("Check search_bunshin_tasks and read_bunshin_task_status before retrying." if effect is EffectOutcome.UNKNOWN
                  else "Use read_bunshin_task_status to inspect the created workflow. Do not submit it again.")
        message += " " + advice
        return CapabilityResult(
            status=RuntimeStatus.ERROR, text=message, llm_text=message,
            recovery_hint=advice,
            structured={"error_type": type(exc).__name__, "retry": "reconcile_first"},
            effect_receipt=EffectReceipt(outcome=effect),
        )


INDIRECT_WRITES = (
    "control_bunshin_workflow", "restart_bunshin_execution", "resolve_bunshin_triage",
    "answer_bunshin_question", "rebind_bunshin_task_delivery", "submit_bunshin_external_product",
    "submit_bunshin_artifact", "submit_bunshin_human_decision",
)

_WORKFLOW_STATUS = {
    "control_workflow": ("accepted",),
    "resume_workflow": ("resumed", "not_resumable", "triage_requires_resolution"),
    "archive_workflow": ("archived",),
    "restart_execution": ("restart_requested",),
    "resolve_triage": ("triage_resolved",),
    "submit_human_decision": ("accepted",),
}


def _confirmed_operation(
    method: str, request: dict[str, Any], result: dict[str, Any],
) -> tuple[EffectOutcome, dict[str, Any]]:
    status = result.get("status")
    if method in _WORKFLOW_STATUS:
        if (status not in _WORKFLOW_STATUS[method] or result.get("workflow_id") != request["workflow_id"]
                or not isinstance(result.get("state"), str) or not result["state"]):
            raise ValueError("invalid workflow receipt")
        if method == "archive_workflow":
            if result.get("archived") is not True or type(result.get("already_archived")) is not bool:
                raise ValueError("invalid archive receipt")
        public = {key: result[key] for key in (
            "status", "state", "reason", "architecture_review", "module_identity_reuse", "next_action",
            "triage", "next_legal_action", "next_legal_actions", "subject", "resolution", "archived",
            "already_archived", "archive_scope", "task_state",
        ) if key in result}
        if status == "not_resumable" or (method == "archive_workflow" and result["already_archived"]):
            return EffectOutcome.NONE, public
        return EffectOutcome.APPLIED, public
    if method == "answer_workflow_question" and result.get("ok") is True and result.get("clarification"):
        return EffectOutcome.APPLIED, {"ok": True}
    if method == "submit_artifact" and status == "published":
        if (result.get("name") == str(request.get("name") or "").strip()
                and result.get("artifact_type") == str(request["artifact_type"]).strip() and result.get("artifact_ref")):
            return EffectOutcome.APPLIED, {key: result[key] for key in ("status", "name", "artifact_type")}
    if method == "submit_external_product" and status == "imported":
        identity = "revision_id" if request.get("target") == "plan" else "node_run_id"
        if result.get("submission_id") == request["submission_id"] and result.get(identity) == request["node_run_id"]:
            return EffectOutcome.APPLIED, {key: result[key] for key in (
                "status", "submission_id", "node_run_id", "candidate_digest",
            ) if key in result}
    if method == "rebind_task_delivery" and type(result.get("changed")) is bool:
        if result.get("task_id") == request["task_id"] and result.get("current") == request["binding"]:
            channel = request["binding"]["channel_id"]
            return (EffectOutcome.APPLIED if result["changed"] else EffectOutcome.NONE,
                    {"task": request["task"], "channel_name": channel, "channel_id": channel, "changed": result["changed"]})
    raise ValueError("invalid Manager operation receipt")


def _submit_operation(
    client: BunshinManagerClient, method: str, request: dict[str, Any], title: str,
) -> CapabilityResult:
    effect = EffectOutcome.UNKNOWN
    try:
        params = {k: v for k, v in request.items() if k != "task"} if method == "rebind_task_delivery" else request
        result = client.request_sync(method, params)
        effect, public = _confirmed_operation(method, request, result)
        if method == "resume_workflow" and public["status"] != "resumed":
            # Triage itself may have changed state. Do not erase that receipt.
            blocked = public["status"] == "triage_requires_resolution"
            public.pop("next_legal_action", None)
            public.pop("next_legal_actions", None)
            public.update(resumed=False, error_code=public["status"], retry="reconcile_first")
            reason = ("Workflow did not resume because triage requires resolution." if blocked
                      else "Workflow cannot resume from its current state.")
            advice = ("Inspect read_bunshin_task_status. Resolve the blocker before using resolve_bunshin_triage."
                      if blocked else "Check read_bunshin_task_status for the current state. Do not repeat resume unchanged.")
            return CapabilityResult(status=RuntimeStatus.ERROR, text=reason, llm_text=_public_result(reason, public).llm_text,
                                    structured=public, recovery_hint=advice, effect_receipt=EffectReceipt(outcome=effect))
        return replace(_public_result(title, public), effect_receipt=EffectReceipt(outcome=effect))
    except Exception as exc:
        if effect is EffectOutcome.UNKNOWN and (rejection := _confirmed_rejection(exc)) is not None:
            return rejection
        if (effect is EffectOutcome.UNKNOWN and method == "rebind_task_delivery"
                and isinstance(exc, BunshinManagerRpcError) and exc.kind == TASK_DELIVERY_REPLAY_FAILED):
            effect = EffectOutcome.APPLIED
            message = "Task delivery binding changed, but replay of pending notifications failed. Do not repeat the binding change."
        else:
            message = ("Manager operation could not be confirmed." if effect is EffectOutcome.UNKNOWN
                       else "Manager responded but result rendering failed.")
        advice = ("Reconcile the current state before retrying. Use read_bunshin_task_status to check the task."
                  if effect is EffectOutcome.UNKNOWN else "Inspect the task with read_bunshin_task_status. Do not repeat the change.")
        message += " " + advice
        return CapabilityResult(
            status=RuntimeStatus.ERROR, text=message, llm_text=message,
            recovery_hint=advice,
            structured={"error_type": type(exc).__name__, "retry": "reconcile_first"},
            effect_receipt=EffectReceipt(outcome=effect),
        )


def _manager_custody(result: CapabilityResult) -> None:
    # The durable Manager owns writes independently of conversation delivery.
    # There is no reversible reservation and no cancellation on an L1 abort.
    receipt = result.effect_receipt
    if receipt is None or receipt.outcome not in {EffectOutcome.NONE, EffectOutcome.NOT_STARTED, EffectOutcome.UNKNOWN, EffectOutcome.APPLIED}:
        raise NativeToolMountError("missing Manager submission receipt")
    if result.status == RuntimeStatus.OK and receipt.outcome not in {EffectOutcome.APPLIED, EffectOutcome.NONE}:
        raise NativeToolMountError("unconfirmed Manager operation")


class _DeliveryReader(Protocol):
    def __call__(self, turn_id: str, requested: str = "", /) -> dict[str, Any]: ...


def _mount_tools(
    register: FacetRegister, runtime_root: Path, client: BunshinManagerClient,
    capture_delivery: _DeliveryReader | None = None,
) -> FacetToolSession:
    provider = BunshinPublicProvider(runtime_root, manager_request=client.request_sync, capture_delivery=capture_delivery,
                                     capture_destination=capture_delivery, manager_queries=ManagerWorkflowQueries(client.request_sync))
    actions: tuple[str, ...] = QUERY_ALIASES
    custody = {}
    if capture_delivery is not None:
        provider.submit_workflow = lambda request: _submit_workflow(client, request)
        provider.submit_operation = lambda method, request, title: _submit_operation(client, method, request, title)
        writes = ("start_bunshin_workflow", *INDIRECT_WRITES)
        actions = (*actions, *writes)
        custody = dict.fromkeys(writes, _manager_custody)
    return mount_native_tool_provider(
        register,
        provider,
        module_id="bunshin",
        lifecycle_scope=MODULE_TIER_DETACHABLE,
        detachable=True,
        actions=actions, custody=custody,
        run_coroutines=True,
    )


class _SchedulePort:
    """Expose the scheduled and private review workflow operations of this attachment."""
    def __init__(self, owner: BunshinManagerProvider) -> None:
        self.background_review = owner.background_review
        self.start_scheduled_run = owner.start_scheduled_run
        self.scheduled_run_status = owner.scheduled_run_status


def register_owned_native_tools(
    register: FacetRegister,
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
    capture_delivery: _DeliveryReader,
    *, enabling: bool = False, role_reads_fd: int | None = None,
) -> FacetToolSession:
    """Called only for the installed first-party declaration selected by bootstrap."""
    check_service_root(runtime_root, "bunshin", enabling=enabling)
    owner = BunshinManagerProvider(
        runtime_root, runtime_db_path=runtime_root / "pal.sqlite3",
        native_model_service=True, exclusive_attachment=True, role_reads_fd=role_reads_fd,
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

    return FacetToolSession(close=close, search_records=session.search_records, events=events.port,
                            probe_idle=lambda: not (events.claim or events.cards or events.pending_ack or events.uncertain),
                            manager_pid=owner.process.pid if owner.process is not None else None,
                       manager_exit=manager_exit(owner.process),
                            deadline_port=(BACKGROUND_WORKFLOWS, _SchedulePort(owner)))
