from __future__ import annotations

import asyncio
import contextlib
import logging
import hashlib
import os
import signal
import subprocess
import sys
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import TYPE_CHECKING, Any, Callable
from uuid import uuid4

from pal.foundation.manager_process import ManagerProcess, confirm_manager, launch_manager
from pal.control import ControlAction
from pal.core.module_registry import MODULE_TIER_DETACHABLE, ModuleHandle
from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message
from pal.foundation.diagnostics import exception_reason
from pal.bunshin.artifacts import ContentAddressedArtifactStore
from pal.bunshin.contracts import AggregateType
from pal.bunshin.ipc import (
    BUNSHIN_RUNTIME_DB_PATH_ENV,
    BunshinManagerClient,
    bunshin_port_path,
    open_manager_connection,
    python_subprocess_env,
    NATIVE_ROLE_MODEL_SERVICE,
    WORKFLOW_QUERY_PROTOCOL,
)
from pal.bunshin.paths import BunshinRuntimeBusy, bunshin_runtime_ownership
from pal.bunshin.repository import BunshinRepository
from pal.bunshin.triage_notice import TRIAGE_PACKET, matches_triage_entry

from pal.bunshin.event_contracts import channel_result_requested, scheduled_terminal_presentation, terminal_has_user_actions, terminal_is_control_only
from pal.bunshin.workflow_capabilities import BunshinPublicProvider
from pal.shared import EventKind

if TYPE_CHECKING:
    from pal.core.main_context import MainContext


_MANAGER_GRACEFUL_DRAIN_TIMEOUT_SECONDS = 600.0


@dataclass(frozen=True)
class BunshinSnapshot:
    mounted: bool = True
    degraded: bool = False
    manager_running: bool = False
    active_count: int = 0
    run_count: int = 0
    pending_event_count: int = 0


@dataclass
class BunshinManagerProvider:
    runtime_root: Path
    context: MainContext | None = None
    runtime_db_path: Path | None = None
    native_model_service: bool = False
    role_reads_fd: int | None = field(default=None, repr=False)
    process: ManagerProcess | subprocess.Popen[bytes] | None = field(default=None, init=False, repr=False)
    last_health: dict[str, Any] = field(default_factory=dict)
    last_error: str = ""
    event_notify: Callable[[], None] | None = None
    _buffered_events: list[dict[str, Any]] = field(default_factory=list, init=False, repr=False)
    _seen_event_keys: set[str] = field(default_factory=set, init=False, repr=False)
    _inflight_event_keys: set[str] = field(default_factory=set, init=False, repr=False)
    _locally_delivered_parts: dict[str, set[str]] = field(
        default_factory=dict,
        init=False,
        repr=False,
    )
    _buffer_lock: threading.Lock = field(default_factory=threading.Lock, init=False, repr=False)
    _event_thread: threading.Thread | None = field(default=None, init=False, repr=False)
    _event_stop: threading.Event = field(default_factory=threading.Event, init=False, repr=False)
    _lifecycle_lock: threading.RLock = field(default_factory=threading.RLock, init=False, repr=False)
    _attached: bool = field(default=False, init=False, repr=False)
    prompt_log_enabled: bool = field(default=False, init=False)
    exclusive_attachment: bool = field(default=False, kw_only=True)

    def __post_init__(self) -> None:
        self.runtime_root = Path(self.runtime_root)
        if self.runtime_db_path is not None:
            self.runtime_db_path = Path(self.runtime_db_path)
        self.client = BunshinManagerClient(self.runtime_root)
        self._lifecycle_client = BunshinManagerClient(self.runtime_root, request_timeout_seconds=5.0)
        self._event_repository = BunshinRepository(self.runtime_root)
        self._event_artifacts = ContentAddressedArtifactStore(self.runtime_root, self._event_repository.artifacts)

    def _process_status(self) -> tuple[int, int | None] | None:
        process = self.process
        if process is None:
            return None
        returncode = process.poll()
        if returncode is not None and self.process is process:
            self.process = None
        return int(process.pid), returncode

    async def background_review(self, request: dict[str, Any]) -> dict[str, Any]:
        return await self.client.request("background_review", request)

    async def start_scheduled_run(self, request: dict[str, Any]) -> dict[str, Any]:
        return await self.client.request("start_scheduled_run", request)

    async def scheduled_run_status(self, workflow_id: str) -> dict[str, Any]:
        # A deliberately requested execution restart replaces the workflow,
        # not the original scheduler occurrence.
        seen = set()
        while workflow_id not in seen:
            seen.add(workflow_id)
            status = await self.client.request("task_status", {"task_id": "__PROACTIVE__", "workflow_id": workflow_id})
            workflow = status.get("workflow") or {}
            replacement = workflow.get("replacement_workflow_id")
            if not replacement:
                return status
            workflow_id = str(replacement)
        raise RuntimeError("scheduled workflow replacement cycle")

    def attach_manager(self) -> dict[str, Any]:
        with self._lifecycle_lock:
            if self._attached:
                return self._require_manager()
            try:
                health = self._start_manager()
                self._attached = True
                self.last_health = health
                self.last_error = ""
                log_policy = self.client.request_sync(
                    "set_prompt_log_enabled",
                    {"enabled": bool(self.prompt_log_enabled)},
                )
                health = {
                    **dict(health),
                    "prompt_log_enabled": bool(log_policy.get("enabled")),
                }
                self.last_health = health
                self._start_event_subscription()
                self.client.request_sync("wake")
                return health
            except Exception as exc:
                self.last_error = f"{exc.__class__.__name__}: {exc}"
                self._attached = False
                self._stop_manager_locked()
                raise

    def detach_manager(self) -> None:
        with self._lifecycle_lock:
            if not self._attached and self._process_status() is None and self._event_thread is None:
                return
            self._attached = False
            try:
                self._stop_manager_locked()
            except Exception:
                self._attached = (self.process is not None if self.exclusive_attachment else self._manager_is_responding())
                raise

    def wake_workflows(self) -> None:
        self._require_manager()
        self.client.request_sync("wake")

    async def refresh_llm_endpoints(self) -> dict[str, Any]:
        await asyncio.to_thread(self._require_manager)
        return await self.client.refresh_llm_endpoints()

    async def set_prompt_log_enabled(self, enabled: bool) -> dict[str, Any]:
        """Apply Core's /log policy to subsequently started role processes."""

        self.prompt_log_enabled = bool(enabled)
        if not self._attached:
            return {
                "ok": True,
                "enabled": self.prompt_log_enabled,
                "manager_running": False,
            }
        return await self.client.request(
            "set_prompt_log_enabled",
            {"enabled": self.prompt_log_enabled},
        )


    def has_pending_events(self) -> bool:
        with self._buffer_lock:
            events = list(self._buffered_events)
            inflight = set(self._inflight_event_keys)
        return any(
            self._buffered_event_key(item) not in inflight
            and self._prepare_delivery_event(item) is not None
            for item in events
        )

    def drain_events_sync(self, *, limit: int = 20, eligible: Callable[[dict[str, Any]], bool] | None = None) -> dict[str, Any]:
        with self._buffer_lock:
            candidates = list(self._buffered_events)
            inflight = set(self._inflight_event_keys)
        events: list[dict[str, Any]] = []
        for item in candidates:
            key = self._buffered_event_key(item)
            if key in inflight:
                continue
            prepared = self._prepare_delivery_event(item)
            if prepared is None:
                continue
            if eligible is not None and not eligible(prepared):
                continue
            with self._buffer_lock:
                if key in self._inflight_event_keys or key not in self._seen_event_keys:
                    continue
                self._inflight_event_keys.add(key)
            events.append(prepared)
            if len(events) >= max(1, int(limit)):
                break
        with self._buffer_lock:
            remaining = len(self._buffered_events)
        return {"events": events, "remaining": remaining}

    def begin_background_delivery(self, event: dict[str, Any]) -> bool:
        from pal.foundation.background_inbox import BackgroundInbox
        if BackgroundInbox(self.runtime_root).begin_delivery(str(event["workflow_id"])):
            return True
        self.mark_background_delivery_uncertain(event)
        return False

    def mark_background_delivery_uncertain(self, event: dict[str, Any]) -> None:
        self.mark_delivery_uncertain(event, background=True)

    def mark_delivery_uncertain(self, event: dict[str, Any], *, background: bool) -> None:
        try:
            if background:
                from pal.foundation.background_inbox import BackgroundInbox
                BackgroundInbox(self.runtime_root).update_delivery(str(event["workflow_id"]), "unknown")
            result = self.client.request_sync("mark_task_delivery_uncertain", {"delivery_id": event["delivery_id"]})
            if result.get("settled") is not True:
                raise RuntimeError("Manager did not confirm uncertain delivery")
        except Exception:
            self.release_event_claim(event)
            raise
        self._discard_buffered_event(event)

    def release_event_claim(self, event: dict[str, Any]) -> None:
        with self._buffer_lock:
            key = self._buffered_event_key(event)
            self._inflight_event_keys.discard(key)
            # One unavailable route cannot starve later independent tasks.
            if self.exclusive_attachment and event.get("task_id"):
                self._buffered_events.sort(key=lambda row: row.get("task_id") == event["task_id"])
        if self.event_notify is not None:
            try:
                self.event_notify()
            except Exception as exc:
                self.last_error = f"Manager event notification failed: {type(exc).__name__}"

    def settle_event(
        self,
        event: dict[str, Any],
        *,
        accepted: bool,
        error: str = "",
    ) -> bool:
        """Commit or retry one event after Core has handled it.

        The manager outbox is acknowledged only after the concrete channel
        endpoint accepted the delivery.  A failed attempt releases the local
        in-flight reservation and leaves the durable outbox pending.
        """
        delivery_id = str(event.get("delivery_id") or "")
        if not accepted:
            try:
                if event.get("background_handoff") and event.get("event_kind") == "workflow_terminal" and channel_result_requested(event):
                    from pal.foundation.background_inbox import BackgroundInbox
                    BackgroundInbox(self.runtime_root).update_delivery(str(event.get("workflow_id") or ""), "failed")
                if delivery_id:
                    result = self.client.request_sync(
                        "defer_task_delivery",
                        {"delivery_id": delivery_id, "error": str(error or "delivery failed")},
                    )
                    if result.get("deferred") is not True:
                        raise RuntimeError("Manager did not confirm deferral")
            except Exception as exc:
                self.last_error = f"Manager delivery deferral failed: {type(exc).__name__}"
            if not delivery_id:
                self._discard_buffered_event(event)
            else:
                self.release_event_claim(event)
            return False
        try:
            if (event.get("event_kind") == "workflow_terminal" or event.get("role") == "workflow") and channel_result_requested(event):
                from pal.foundation.background_inbox import BackgroundInbox
                BackgroundInbox(self.runtime_root).update_delivery(str(event.get("workflow_id") or ""), "delivered")
            if delivery_id:
                suppress = terminal_is_control_only(event.get("event_kind"), event) and not terminal_has_user_actions(event)
                result = self.client.request_sync(
                    "suppress_task_delivery" if suppress else "ack_task_delivery",
                    {"delivery_id": delivery_id},
                )
                if result.get("acknowledged") is not True:
                    raise RuntimeError("Manager did not acknowledge delivery")
        except Exception as exc:
            # Retain accepted part keys so retrying the ACK cannot resend them.
            self.last_error = f"Manager delivery acknowledgement failed: {type(exc).__name__}"
            self.release_event_claim(event)
            return False
        self._discard_buffered_event(event)
        return True

    def _discard_buffered_event(self, event: dict[str, Any]) -> None:
        key = self._buffered_event_key(event)
        delivery_id = str(event.get("delivery_id") or "")
        with self._buffer_lock:
            self._buffered_events = [
                item
                for item in self._buffered_events
                if self._buffered_event_key(item) != key
            ]
            self._inflight_event_keys.discard(key)
            self._seen_event_keys.discard(key)
            if delivery_id:
                self._locally_delivered_parts.pop(delivery_id, None)

    def current_triage_entry(self, event: dict[str, Any]) -> bool:
        return matches_triage_entry(self._event_repository, event)

    def may_send_event(self, event: dict[str, Any]) -> bool:
        if self._event_repository.deliveries.may_send_interaction_delivery(event):
            return True
        self._discard_buffered_event(event)
        return False

    def validate_memory_proposal_source(self, source: dict[str, Any]) -> bool:
        result = self.client.request_sync("validate_memory_proposal_source", {"source": source})
        return bool(result.get("valid"))

    def verified_delivery_digest(self, path: str, *, review: bool = False) -> str:
        """Only a published, content-addressed product can be sent as a task file."""
        source = Path(path)
        digest = source.name
        expected = self._event_artifacts.root / digest[:2] / digest
        if (len(digest) != 64 or not source.is_absolute() or source != expected
                or source.is_symlink() or source.parent.is_symlink()):
            raise ValueError("invalid task attachment location")
        record = self._event_repository.artifacts.read_artifact_record(digest)
        allowed = ({"ArchitectureHumanReviewMarkdownArtifact", "TaskLedgerYamlArtifact"} if review else
                   {"TaskDeliverableArtifact", "VerifiedReportArtifact", "GitFormatPatchArtifact", "VerificationReportArtifact"})
        if not record or record.get("storage_path") != str(expected) or record.get("artifact_type") not in allowed:
            raise ValueError("unavailable task attachment")
        return hashlib.sha256(self._event_artifacts.read_bytes(digest)).hexdigest()

    def delivered_event_parts(self, event: dict[str, Any]) -> set[str]:
        delivery_id = str(event.get("delivery_id") or "").strip()
        if not delivery_id:
            return set()
        with self._buffer_lock:
            local = set(self._locally_delivered_parts.get(delivery_id, set()))
        result = self.client.request_sync(
            "list_task_delivery_parts",
            {"delivery_id": delivery_id},
        )
        parts = result.get("parts")
        if not isinstance(parts, (list, tuple)) or any(not isinstance(item, str) or not item.strip() for item in parts):
            raise RuntimeError("Manager returned invalid delivery parts")
        # Repeat the receipt, never the channel send, if an earlier part ACK
        # did not reach the durable store.
        for key in sorted(local.difference(parts)):
            if not self.settle_event_part(event, key):
                raise RuntimeError("Manager did not confirm accepted delivery part")
        return local.union(parts)

    def settle_event_part(self, event: dict[str, Any], part_key: str) -> bool:
        delivery_id = str(event.get("delivery_id") or "").strip()
        normalized_part_key = str(part_key or "").strip()
        if not delivery_id or not normalized_part_key:
            return False
        # Keep the accepted part locally before the IPC acknowledgement. This
        # prevents an ACK retry in the same provider process from replaying a
        # channel side effect even if the manager reply is lost.
        with self._buffer_lock:
            self._locally_delivered_parts.setdefault(delivery_id, set()).add(
                normalized_part_key
            )
        result = self.client.request_sync(
            "ack_task_delivery_part",
            {"delivery_id": delivery_id, "part_key": normalized_part_key},
        )
        return result.get("acknowledged") is True

    def _prepare_delivery_event(self, event: dict[str, Any]) -> dict[str, Any] | None:
        item = dict(event)
        # Retire previously queued internal terminal notices without requiring
        # a live channel or falling back to a recovery socket.
        if terminal_is_control_only(item.get("event_kind"), item.get("payload") or {}) and not terminal_has_user_actions(item.get("payload") or {}):
            return item
        delivery_id = str(item.get("delivery_id") or "")
        if not delivery_id:
            return item
        if not self.may_send_event(item):
            return None
        if item.get("event_kind") == "workflow_terminal" and item.get("frozen_delivery_binding"):
            try:
                item = self._scheduled_terminal_projection(item)
            except Exception as exc:
                # Never fall back to the stale rendered packet when the bound
                # immutable receipt cannot be read. Leave the outbox pending.
                self.last_error = exception_reason(exc)
                return None
        task_id = str(item.get("task_id") or "")
        binding_row = self._event_repository.delivery_bindings.read_task_delivery(task_id)
        binding = dict(item.get("frozen_delivery_binding") or (binding_row or {}).get("current") or {})
        triage = item.get("event_kind") == TRIAGE_PACKET
        if triage or (self.exclusive_attachment and self.native_model_service):
            # The native Hub checks current endpoint membership and the live
            # session. Never resolve the task against the latest active user.
            if not binding and not triage:
                return None
            item["payload"] = {**dict(item.get("payload") or {}), "route": {
                "endpoint_id": binding.get("channel_id"), "channel_kind": binding.get("channel_kind"),
                "reply_target": binding.get("reply_target"), "control_scope_key": binding.get("control_scope_key"),
            }}
            if item.get("event_kind") in {"approval_requested", "clarification_requested", "architecture_review_pending"}:
                if not binding_row or item.get("frozen_delivery_binding"):
                    return None
                item["payload"]["binding_version"] = binding_row["binding_version"]
            return item
        route = self._live_route_for_binding(binding)
        if route is None and not item.get("frozen_delivery_binding"):
            route = self._recovery_socket_route(delivery_id)
        if route is None:
            return None
        payload = dict(item.get("payload") or {})
        payload["route"] = route
        item["payload"] = payload
        return item

    def _scheduled_terminal_projection(self, item: dict[str, Any]) -> dict[str, Any]:
        """Render scheduled channel text from the accepted immutable receipt.

        Old outbox packets may still contain private file attachments and an
        appended internal follow-up. Keep their identity and part receipts,
        but use the same presentation contract as newly published results.
        """
        payload = dict(item.get("payload") or {})
        payload.pop("attachments", None)
        if payload.get("status") == "completed":
            if not scheduled_terminal_presentation(item):
                raise ValueError("scheduled completion has no bound delivery receipt")
            workflow = self._event_repository.snapshots.read_snapshot(
                AggregateType.WORKFLOW, str(item.get("workflow_id") or ""),
            )
            ref = dict(payload["result_artifact_ref"])
            if (workflow is None or workflow.state != "COMPLETED" or not workflow.payload.get("scheduled_run_id")
                    or dict(workflow.payload.get("result_artifact_ref") or {}) != ref
                    or dict(workflow.payload.get("frozen_delivery_binding") or {}) != item["frozen_delivery_binding"]):
                raise ValueError("scheduled terminal receipt does not match the workflow")
            receipt = self._event_artifacts.read_json(ref)
            if receipt.get("schema_version") != "5" or not isinstance(receipt.get("result_text"), str):
                raise ValueError("scheduled terminal receipt does not contain result text")
            payload["summary"] = receipt["result_text"]
        return {**item, "payload": payload}

    def _live_route_for_binding(
        self,
        binding: dict[str, Any],
    ) -> dict[str, Any] | None:
        if self.context is None:
            return None
        runtime = self.context.port_registry.get("channel:channel")
        channel_id = str(binding.get("channel_id") or "")
        endpoint = runtime.get_endpoint(channel_id) if runtime is not None else None
        if endpoint is None or not endpoint.attached or not endpoint.enabled:
            return None
        inspect_health = getattr(endpoint, "inspect_health", None)
        health = inspect_health() if callable(inspect_health) else {}
        if isinstance(health, dict) and health.get("healthy") is False:
            return None
        target = dict(binding.get("reply_target") or {})
        sessions = getattr(endpoint, "sessions", None)
        if isinstance(sessions, dict):
            session_id = str(target.get("session_id") or "")
            session = sessions.get(session_id)
            if session is None or bool(getattr(session, "closed", False)):
                return None
            target["request_id"] = (
                f"task-notification:{uuid4().hex}"
            )
        if not target:
            return None
        return {
            "endpoint_id": channel_id,
            "channel_kind": str(endpoint.endpoint.channel_kind if binding.get("channel_kind") == "unknown" else binding.get("channel_kind") or endpoint.endpoint.channel_kind),
            "reply_target": target,
            "control_scope_key": str(
                binding.get("control_scope_key")
                or target.get("control_scope_key")
                or f"{endpoint.endpoint.channel_kind}:{channel_id}"
            ),
        }

    def _recovery_socket_route(self, delivery_id: str) -> dict[str, Any] | None:
        if self.context is None:
            return None
        runtime = self.context.port_registry.get("channel:channel")
        endpoints = runtime.list_endpoints() if runtime is not None else ()
        expected_path = (Path(self.runtime_root) / "pal.sock").resolve(strict=False)
        for endpoint in endpoints:
            if str(endpoint.endpoint.channel_kind or "") != "socket":
                continue
            socket_path = Path(
                getattr(endpoint, "socket_path", None) or endpoint.endpoint.binding_key
            ).expanduser().resolve(strict=False)
            if socket_path != expected_path or not endpoint.attached or not endpoint.enabled:
                continue
            inspect_health = getattr(endpoint, "inspect_health", None)
            health = inspect_health() if callable(inspect_health) else {}
            if isinstance(health, dict) and health.get("healthy") is False:
                continue
            sessions = getattr(endpoint, "sessions", {})
            live = [
                session
                for session in sessions.values()
                if not bool(getattr(session, "closed", False))
            ]
            if not live:
                return None
            session = live[-1]
            request_id = f"task-notification:{delivery_id}"
            target = {
                "session_id": str(session.session_id),
                "request_id": request_id,
                "control_scope_key": (
                    f"socket:{endpoint.endpoint.endpoint_id}:{session.session_id}"
                ),
            }
            return {
                "endpoint_id": endpoint.endpoint.endpoint_id,
                "channel_kind": "socket",
                "reply_target": target,
                "control_scope_key": target["control_scope_key"],
            }
        return None

    @staticmethod
    def _buffered_event_key(event: dict[str, Any]) -> str:
        return str(event.get("delivery_id") or "") or "|".join(
            (
                str(event.get("event_kind") or ""),
                str(event.get("workflow_id") or ""),
                str(event.get("run_id") or ""),
            )
        )

    async def handle_control_action_async(self, action: ControlAction) -> str:
        if action.action_kind in {"bunshin_human_decision", "bunshin_v2_human_decision"}:
            decision = str(action.args.get("decision") or "").strip().lower()
            if decision == "edit" and not str(
                action.args.get("edit_instruction") or ""
            ).strip():
                return "Reply with the exact architecture edit instruction, then submit it with submit_bunshin_human_decision."
            try:
                from pal.bunshin.service import BunshinWorkflowService
                result = await asyncio.to_thread(
                    BunshinWorkflowService(self.runtime_root).submit_human_decision,
                    {
                        "decision_token": str(action.args.get("decision_token") or ""),
                        "decision": decision,
                        **(
                            {
                                "edit_instruction": str(
                                    action.args.get("edit_instruction") or ""
                                ),
                            }
                            if decision == "edit"
                            else {}
                        ),
                        "actor": str(action.args.get("actor_id") or "pal"),
                        "source_channel": "control",
                    },
                )
                await asyncio.to_thread(self.wake_workflows)
                return f"Bunshin architecture decision recorded ({result.get('state') or decision})."
            except Exception as exc:
                return f"Bunshin architecture decision was not applied: {exc}"
        if action.action_kind == "bunshin_approval_decision":
            payload = {
                "approval_id": str(action.args.get("approval_id") or action.target_id or ""),
                "decision": str(action.args.get("decision") or ""),
                "run_id": str(action.args.get("run_id") or ""),
                "bunshin_id": str(action.args.get("bunshin_id") or ""),
            }
            try:
                await asyncio.to_thread(self._require_manager)
                await asyncio.to_thread(self.client.send_decision_sync, payload)
                return "Bunshin approval decision recorded."
            except Exception as exc:
                return f"Bunshin approval decision failed: {exc}"
        if action.action_kind == "bunshin_question_answer":
            try:
                await asyncio.to_thread(self._require_manager)
                await asyncio.to_thread(self.client.send_clarification_sync, dict(action.args))
                return "Bunshin clarification recorded."
            except Exception as exc:
                return f"Bunshin clarification failed: {exc}"
        return ""

    def _start_manager(self) -> dict[str, Any]:
        status = self._process_status()
        if status is not None and status[1] is None:
            try:
                owned_health = self._lifecycle_client.health_sync()
            except Exception:
                self._stop_process_only(kill_process_group=True)
            else:
                try:
                    health = self._validate_service(owned_health)
                    if self._pid_from_health(health) != status[0]:
                        raise RuntimeError("bunshin manager endpoint is not owned by this plugin attachment")
                    return health
                except Exception:
                    self._stop_process_only(kill_process_group=True)
                    if self.exclusive_attachment:
                        raise
                    self._retire_existing_manager(owned_health)
        elif status is not None:
            self._stop_process_only()
        try:
            existing_health = self._lifecycle_client.health_sync()
        except Exception:
            existing_health = None
        if existing_health is not None:
            if self.exclusive_attachment:
                raise RuntimeError("bunshin manager already owned by another attachment")
            # A manager not represented by the local process reference is not owned by
            # this plugin attachment. Retire it instead of silently adopting it.
            self._retire_existing_manager(existing_health)
        self._cleanup_stale_endpoint()
        self.runtime_root.mkdir(parents=True, exist_ok=True)
        argv = [
            sys.executable,
            *(["-I"] if self.exclusive_attachment else []),
            "-m",
            "pal.bunshin.manager_main",
            "--runtime-root",
            str(self.runtime_root),
        ]
        child_env = python_subprocess_env()
        if self.native_model_service:
            argv.append("--native-model-service")
        child_env.pop("PAL_BUNSHIN_NATIVE_MODEL_RPC", None)
        if self.runtime_db_path is not None:
            argv.extend(("--runtime-db-path", str(self.runtime_db_path)))
            child_env[BUNSHIN_RUNTIME_DB_PATH_ENV] = str(self.runtime_db_path)
        process = launch_manager(
            argv,
            env=child_env,
            start_new_session=True,
            **({"endpoint": ("--role-reads-fd", self.role_reads_fd)} if self.role_reads_fd is not None else {}),
        )
        self.process = process
        for _ in range(150):
            current = self._process_status()
            if current is None or current[1] is not None:
                self._stop_process_only()
                raise RuntimeError("bunshin manager exited during startup")
            try:
                health = self._validate_service(self._lifecycle_client.health_sync())
                if self._pid_from_health(health) != current[0]:
                    raise RuntimeError("bunshin manager endpoint is not owned by this plugin attachment")
                confirm_manager(process, current[0])
                return health
            except Exception:
                time.sleep(0.2)
        self._stop_process_only(kill_process_group=True)
        raise RuntimeError("bunshin manager failed to start")

    def _stop_manager(self, *, force: bool = False) -> None:
        _ = force
        self.detach_manager()

    def _stop_manager_locked(self) -> None:
        self._event_stop.set()
        process = self.process
        exited_before_drain = isinstance(process, ManagerProcess) and process.poll() is not None
        if self.exclusive_attachment:
            # The Manager's SIGTERM handler requests its normal graceful drain.
            # Address only the child handle, never the well-known RPC socket:
            # a failed attachment or a replacement may have a different owner.
            if process is not None and process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=_MANAGER_GRACEFUL_DRAIN_TIMEOUT_SECONDS + 1.0)
                except subprocess.TimeoutExpired:
                    self._stop_process_only(kill_process_group=True)
        else:
            graceful_requested = self._request_graceful_shutdown()
            process_status = self._process_status()
            if process_status is not None and process_status[1] is None and graceful_requested:
                with contextlib.suppress(Exception):
                    self._wait_local_process(
                        timeout=_MANAGER_GRACEFUL_DRAIN_TIMEOUT_SECONDS + 1.0
                    )
        self._stop_process_only(kill_process_group=True)
        thread = self._event_thread
        if thread is not None and thread is not threading.current_thread():
            thread.join(timeout=1.0)
            if thread.is_alive() and self.exclusive_attachment:
                raise RuntimeError("bunshin event subscription did not stop")
        self._event_thread = None
        if self.exclusive_attachment:
            if process is not None and process.returncode != 0:
                if not exited_before_drain:
                    raise RuntimeError(f"bunshin manager exited with status {process.returncode}")
                # A pre-existing crash is a service failure. Once its exit
                # and subscription join are acknowledged the old attachment
                # owns no resources and the Hub may publish a replacement.
                self.last_error = f"bunshin manager exited before drain with status {process.returncode}"
                logging.getLogger(__name__).error(self.last_error)
        else:
            if self._manager_is_responding():
                raise RuntimeError("bunshin manager did not stop during detach")
            self._cleanup_stale_endpoint()
        self.last_health = {}
        # A manager/process boundary ends the local delivery attempt, not the
        # durable event.  Let a reattached provider retry buffered events.
        with self._buffer_lock:
            self._inflight_event_keys.clear()

    def _stop_process_only(self, *, kill_process_group: bool = False) -> None:
        process = self.process
        if process is None:
            return
        self.process = None
        if process.poll() is None:
            with contextlib.suppress(ProcessLookupError):
                if os.name == "nt" or not kill_process_group:
                    process.kill()
                else:
                    os.killpg(process.pid, signal.SIGKILL)
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired as exc:
            raise RuntimeError(
                "Bunshin manager did not exit after its one-shot termination; replacement remains fenced"
            ) from exc

    def _wait_local_process(self, *, timeout: float) -> int | None:
        process = self.process
        if process is None:
            return None
        return process.wait(timeout=timeout)

    def _require_manager(self) -> dict[str, Any]:
        with self._lifecycle_lock:
            if not self._attached:
                raise RuntimeError("bunshin sidecar is detached")
            health = self._validate_service(self.client.health_sync())
            self.last_health = health
            return health

    def _validate_service(self, health: dict[str, Any]) -> dict[str, Any]:
        return self.validate_manager_health(health, native=self.native_model_service)

    @classmethod
    def validate_manager_health(cls, health: dict[str, Any], *, native: bool) -> dict[str, Any]:
        """Check a Manager receipt independently of process ownership."""
        checked = cls._validate_health(health)
        if native and (
            checked.get("llm_model_service") != NATIVE_ROLE_MODEL_SERVICE
            or checked.get("native_memory_checks") is not True
        ):
            raise RuntimeError("bunshin manager did not publish the required native role service")
        if native and checked.get("workflow_query_protocol") != WORKFLOW_QUERY_PROTOCOL:
            raise RuntimeError("bunshin manager workflow query protocol is incompatible")
        return checked

    @staticmethod
    def _validate_health(health: dict[str, Any]) -> dict[str, Any]:
        if not bool(health.get("ok")) or str(health.get("health_source") or "") not in {"bunshin_manager", "bunshin_v2_manager"}:
            raise RuntimeError("bunshin manager health check failed")
        if str(health.get("lifecycle_protocol") or "") != "plugin_raii.v1":
            raise RuntimeError("bunshin manager lifecycle protocol is incompatible")
        if bool(health.get("shutdown_requested")):
            raise RuntimeError("bunshin manager is shutting down")
        return dict(health)

    def _retire_existing_manager(self, health: dict[str, Any] | None = None) -> None:
        if health is not None:
            self._validate_health(dict(health))
        graceful_requested = self._request_graceful_shutdown()
        if graceful_requested:
            self._wait_for_manager_exit(
                timeout_seconds=_MANAGER_GRACEFUL_DRAIN_TIMEOUT_SECONDS + 1.0,
            )
        if self._manager_is_responding():
            raise RuntimeError(
                "existing bunshin manager did not stop; replacement remains fenced"
            )
        self._cleanup_stale_endpoint()

    def _request_graceful_shutdown(self) -> bool:
        try:
            result = self._lifecycle_client.shutdown_sync(
                graceful=True,
                timeout_seconds=_MANAGER_GRACEFUL_DRAIN_TIMEOUT_SECONDS,
            )
        except Exception:
            return False
        return bool(result.get("ok"))

    @staticmethod
    def _pid_from_health(health: dict[str, Any]) -> int | None:
        try:
            pid = int(health.get("manager_pid") or 0)
        except (TypeError, ValueError):
            return None
        return pid if pid > 1 and pid != os.getpid() else None

    def _manager_is_responding(self) -> bool:
        try:
            health = self._lifecycle_client.health_sync()
            return bool(health.get("ok")) and str(health.get("health_source") or "") in {"bunshin_manager", "bunshin_v2_manager"}
        except Exception:
            return False

    def _wait_for_manager_exit(self, *, timeout_seconds: float) -> None:
        deadline = time.monotonic() + max(0.0, timeout_seconds)
        while self._manager_is_responding() and time.monotonic() < deadline:
            time.sleep(0.05)

    def _cleanup_stale_endpoint(self) -> None:
        with contextlib.suppress(BunshinRuntimeBusy), bunshin_runtime_ownership(self.runtime_root):
            for path in (self.client.socket_path, bunshin_port_path(self.runtime_root)):
                path.unlink(missing_ok=True)

    def _start_event_subscription(self) -> None:
        if self._event_thread is not None and self._event_thread.is_alive():
            return
        self._event_stop.clear()
        self._event_thread = threading.Thread(
            target=self._event_subscription_thread,
            name="pal-bunshin-events",
            daemon=True,
        )
        self._event_thread.start()

    def _event_subscription_thread(self) -> None:
        while not self._event_stop.is_set():
            try:
                asyncio.run(self._event_subscription_loop())
            except Exception as exc:
                if self._event_stop.is_set():
                    return
                self.last_error = f"event subscription failed: {exc.__class__.__name__}: {exc}"
                time.sleep(0.25)

    async def _event_subscription_loop(self) -> None:
        reader, writer = await open_manager_connection(self.runtime_root)
        request_id = f"sub_{uuid4().hex[:16]}"
        try:
            writer.write(
                pack_sidecar_message(
                    {"type": "request", "id": request_id, "method": "subscribe_events", "params": {}}
                )
            )
            await writer.drain()
            response = await read_sidecar_message(reader)
            if str(response.get("id") or "") != request_id or not bool(response.get("ok")):
                raise RuntimeError("bunshin event subscription rejected")
            while not self._event_stop.is_set():
                frame = await read_sidecar_message(reader)
                event = frame.get("event") if str(frame.get("type") or "") == "event" else None
                if isinstance(event, dict):
                    self._buffer_event(event)
        finally:
            writer.close()
            with contextlib.suppress(Exception):
                await writer.wait_closed()

    def _buffer_event(self, event: dict[str, Any]) -> None:
        if str(event.get("event_kind") or "") == "progress":
            return
        key = self._buffered_event_key(event)
        with self._buffer_lock:
            if key in self._seen_event_keys:
                return
            self._seen_event_keys.add(key)
            self._buffered_events.append(dict(event))
        if self.event_notify is not None:
            self.event_notify()


def register_with_core(
    context: MainContext,
    service: object | None = None,
    *,
    runtime_root: Path | None = None,
    runtime_db_path: Path | None = None,
) -> ModuleHandle:
    from pal.bunshin.source import BunshinControlEventHandler, BunshinEventSource
    from pal.control.runtime_contracts import CORE_CONTROL
    from pal.core.control_action_registry import ControlActionSpec
    _ = service
    controls = context.port_registry.observe(CORE_CONTROL)
    from pal.shared.background_protocol import BACKGROUND_WORKFLOWS
    resolved_root = Path(runtime_root or context.execution_runtime.runtime_root or Path.cwd() / ".pal-bunshin")
    manager = BunshinManagerProvider(
        runtime_root=resolved_root,
        context=context,
        runtime_db_path=runtime_db_path, native_model_service=context.native_model_service,
    )
    public = BunshinPublicProvider(
        runtime_root=resolved_root,
        context=context,
        wake_manager=manager.wake_workflows,
        manager_request=manager.client.request_sync,
    )
    manager.prompt_log_enabled = controls.current.snapshot().prompt_log_enabled
    manager.event_notify = controls.current.notify_ready
    source = BunshinEventSource(provider=manager)
    handler = BunshinControlEventHandler(provider=manager, controls=controls.current)

    async def control_action(action: ControlAction) -> None:
        text = await manager.handle_control_action_async(action)
        if text:
            await controls.current.reply(action, text)

    async def refresh_endpoints(payload) -> None:
        await manager.refresh_llm_endpoints()

    async def update_logging(payload) -> None:
        await manager.set_prompt_log_enabled(bool(payload["enabled"]))
    event_kinds = (
        EventKind.APPROVAL_REQUEST,
        EventKind.BUNSHIN_TERMINAL,
        EventKind.BUNSHIN_STANDALONE_REVIEW_COMPLETED,
        EventKind.BUNSHIN_CLARIFICATION_REQUEST,
        EventKind.BUNSHIN_CLARIFICATION_RESOLVED,
        EventKind.BUNSHIN_ARCHITECTURE_REVIEW_PENDING,
        EventKind.BUNSHIN_ARCHITECTURE_REVIEW_RESOLVED,
    )
    handle = ModuleHandle(
        module_id="bunshin",
        tier=MODULE_TIER_DETACHABLE,
        detachable=True,
        introspection_provider=public,
        event_sources=[source],
        event_handlers={kind: [handler] for kind in event_kinds},
        control_action_handlers={
            "bunshin_approval_decision": ControlActionSpec(control_action),
            "bunshin_question_answer": ControlActionSpec(control_action),
            "bunshin_human_decision": ControlActionSpec(control_action),
            "bunshin_v2_human_decision": ControlActionSpec(control_action),  # delivered buttons
        },
        control_observers={"llm.endpoints.changed": refresh_endpoints,
                           "core.prompt_log.changed": update_logging},
        ports={"bunshin": manager, "bunshin_workflows": public, "bunshin_v2": public, "background_workflows": manager},
        port_contracts=(BACKGROUND_WORKFLOWS,),  # installed workflow consumers
        shutdown_sync=manager._stop_manager,
    )

    context.register_module(handle)
    context.event_source_registry.attach("bunshin", source)
    for kind in event_kinds:
        context.event_handler_registry.register(kind, handler, owner=handle, module_id="bunshin")
    return handle


def inspect_bunshin(provider: BunshinManagerProvider) -> BunshinSnapshot:
    try:
        health = provider._require_manager()
        return BunshinSnapshot(
            mounted=True,
            manager_running=bool(health.get("ok")),
            active_count=int(health.get("active_count") or 0),
            run_count=int(health.get("run_count") or 0),
            pending_event_count=int(health.get("pending_event_count") or 0),
        )
    except Exception:
        return BunshinSnapshot(mounted=provider._attached, degraded=True)
