from __future__ import annotations

from pal.execution.tool_semantics import (
    DIRECT_LOCAL_READ,
    INDIRECT_CONTROL,
    INDIRECT_LOCAL_WRITE,
)
from pal.execution.tool_facade import EffectOutcome, EffectReceipt, StrictToolModel, ToolAffordance, ToolGuidance, ToolRejectedError
from pal.execution.contracts import CapabilityResult
from pal.foundation.diagnostics import exception_reason
from pydantic import Field

from pal.execution.generated_tool_models import (
    ProactiveCapabilitiesProactiveIntrospectionProviderCreateInput,
    ProactiveCapabilitiesProactiveIntrospectionProviderManageTaskInput,
    ProactiveCapabilitiesProactiveIntrospectionProviderListRunsInput,
    ProactiveCapabilitiesProactiveIntrospectionProviderSetDestinationInput,
    ProactiveCapabilitiesProactiveIntrospectionProviderUpdateScheduleInput,
)

from collections.abc import Callable
from dataclasses import dataclass
from datetime import datetime, timezone
from typing import TYPE_CHECKING
from zoneinfo import ZoneInfo, ZoneInfoNotFoundError

from pal.core.module_registry import MODULE_TIER_DETACHABLE, ModuleHandle
from pal.proactive.runtime import ProactiveManager
from pal.shared.proactive_protocol import SILENT_ONCE_SCHEDULER
from pal.shared import (
    INTROSPECTION_NAMESPACE,
    OPERATION_NAMESPACE,
    EventKind,
    IntrospectionCall,
    IntrospectionResult,
    RuntimeStatus,
    SourceKind,
    capability_action,
    capability_node,
)
from pal.shared.result_rendering import render_diagnostic_record_for_llm
from pal.shared.inspection import inspection_snapshot

if TYPE_CHECKING:
    from pal.core.main_context import MainContext


PROACTIVE_MODULE_ID = "proactive"
_PROACTIVE_SCHEDULE_CADENCES = {"manual", "cron", "once"}


@dataclass(frozen=True)
class ProactiveSnapshot:
    registered_proactive_tasks: int
    pending_triggers: int
    triggered_runs: int
    mounted: bool = True
    degraded: bool = False


@dataclass(frozen=True)
class ProactiveTarget:
    proactive_id: str
    goal: str
    method: str
    skill_refs: list[str]
    out_channel_id: str | None
    enabled: bool
    out_reply_target: dict[str, object]
    schedule: dict[str, object]
    next_due_at: str | None
    last_run_at: str | None


class ProactiveTaskReadInput(StrictToolModel):
    name: str = Field(min_length=1, description="Task name returned by list_proactive_tasks.")


class ProactiveTaskRunsInput(ProactiveCapabilitiesProactiveIntrospectionProviderListRunsInput):
    name: str = Field(min_length=1, description="Task name returned by list_proactive_tasks.")


def _task_text(title: str, payload: dict) -> str:
    """Keep routing facts available to operators without sending them to the model."""
    def public_run(row: dict) -> dict:
        metadata = row.get("trigger_metadata")
        if not isinstance(metadata, dict):
            return row
        return {**row, "trigger_metadata": {
            key: value for key, value in metadata.items() if key not in {"definition", "dispatch_request"}
        }}

    public = dict(payload)
    if "out_reply_target" in public:
        public["has_reply_target"] = bool(public.pop("out_reply_target"))
    if isinstance(public.get("run"), dict):
        public["run"] = public_run(public["run"])
    if isinstance(public.get("items"), list):
        public["items"] = [public_run(row) for row in public["items"]]
    return render_diagnostic_record_for_llm(title, public)


@capability_node(
    namespace=INTROSPECTION_NAMESPACE,
    scope="proactive",
    kind="proactive_task",
    source="builtin:proactive",
    target_kind="proactive_task",
    iterable_resolver="iter_proactive_tasks",
    target_id_resolver="resolve_proactive_id",
    target_label_resolver="resolve_proactive_label",
)
@capability_node(
    namespace=OPERATION_NAMESPACE,
    scope="module",
    kind="module",
    source="builtin:proactive",
    target_kind="module",
)
@capability_node(
    namespace=INTROSPECTION_NAMESPACE,
    scope="module",
    kind="module",
    source="builtin:proactive",
    target_kind="module",
)
@dataclass
class ProactiveIntrospectionProvider:
    manager: ProactiveManager
    module_id: str = PROACTIVE_MODULE_ID
    mounted: bool = True
    degraded: bool = False
    refresh_capabilities: Callable[[], None] | None = None
    context: MainContext | None = None
    dispatch_available: bool | Callable[[], bool] = True
    destination_resolver: Callable[[str | None, dict[str, object] | None, bool], tuple[str, dict[str, object]]] | None = None

    def _current_delivery_binding(self, call: IntrospectionCall) -> dict[str, object]:
        runtime = self.context.execution_runtime if self.context is not None else None
        turn_io = runtime.turn_io if runtime is not None else None
        return dict(turn_io.capture_delivery_binding(call.meta.get("turn_id"))) if turn_io is not None else {}

    def _resolve_destination(
        self, call: IntrospectionCall, *, endpoint_id: str | None = None,
        reply_target: dict[str, object] | None = None,
        allow_empty_target: bool = False,
    ) -> tuple[str, dict[str, object]]:
        if self.destination_resolver is not None:
            return self.destination_resolver(endpoint_id, reply_target, allow_empty_target)
        current = self._current_delivery_binding(call)
        channel = self.context.port_registry.get("channel:channel") if self.context is not None else None
        resolve = getattr(channel, "resolve_output_destination", None)
        if not callable(resolve):
            raise ValueError("Channel destination resolver is unavailable; inspect list_channel_endpoints before creating or moving a scheduled output.")
        result = resolve(endpoint_id=endpoint_id, reply_target=reply_target, current_binding=current,
                         allow_empty_target=allow_empty_target)
        return str(result["channel_id"]), dict(result["reply_target"])

    def iter_proactive_tasks(self, *, include_history: bool = True) -> list[ProactiveTarget]:
        items: list[ProactiveTarget] = []
        for definition in sorted(self.manager.registered.values(), key=lambda item: item.proactive_id):
            items.append(
                ProactiveTarget(
                    proactive_id=definition.proactive_id,
                    goal=definition.goal,
                    method=definition.method,
                    skill_refs=list(definition.skill_refs),
                    out_channel_id=definition.out_channel_id,
                    enabled=definition.enabled,
                    out_reply_target=dict(definition.out_reply_target),
                    schedule=dict(definition.schedule),
                    next_due_at=self.manager.schedule_engine.next_due_at(definition.proactive_id),
                    last_run_at=self._last_run_at_for(definition.proactive_id) if include_history else None,
                )
            )
        return items

    def resolve_proactive_id(self, target: ProactiveTarget) -> str:
        return target.proactive_id

    def resolve_proactive_label(self, target: ProactiveTarget) -> str:
        return target.proactive_id

    @capability_action(
        namespace=INTROSPECTION_NAMESPACE,
        scope="module",
        action_name="show",
        guidance=ToolGuidance(
            search_domain="proactive",
            search_domain_description="Schedule future work and inspect past runs.",
            search_objects=('status',),
            search_terms=('state', 'show', 'get',),
            purpose="Inspect scheduler module health and proactive runtime status.",
            use_when="Diagnosing proactive system health — how many tasks registered, pending triggers, triggered runs.",
            do_not_use_when="Listing specific tasks (use list_proactive_tasks). Checking one task's details (use read_proactive_task).",
            failure_next_steps="If absent, use manage_plugin operation=attach with name='proactive'.",
        ),
        aliases=("inspect_proactive_status",),
    )
    def show(self, call: IntrospectionCall) -> IntrospectionResult:
        _ = call
        snapshot = inspect_proactive(self)
        available = self.dispatch_available() if callable(self.dispatch_available) else self.dispatch_available
        payload = inspection_snapshot({**snapshot.__dict__,
            "degraded": snapshot.degraded or not available,
            "dispatch_available": available and self.manager.repository is not None,
        })
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="proactive snapshot",
            structured=payload,
            llm_text=render_diagnostic_record_for_llm("Proactive hub", payload),
        )

    @capability_action(
        namespace=INTROSPECTION_NAMESPACE,
        scope="module",
        action_name="list",
        guidance=ToolGuidance(
            search_objects=('task', 'tasks'),
            search_terms=('scheduled', 'schedule', 'automation', 'automations', 'reminder', 'reminders',),
            purpose="List proactive task names, brief goals, schedule summaries, next due time and enabled status.",
            use_when='Checking what scheduled, recurring, reminder, or push tasks exist. The authoritative source for proactive task inventory. An empty list means no proactive tasks are registered.',
            do_not_use_when="Checking module-level health (use inspect_proactive_status). Checking one task's run history (use list_proactive_runs).",
            failure_next_steps="Read-only. If empty, no proactive tasks are configured. Use upsert_proactive_task to add one.",
        ),
        aliases=("list_proactive_tasks",),
        execution=DIRECT_LOCAL_READ,
    )
    def list(self, call: IntrospectionCall) -> IntrospectionResult:
        _ = call
        items = []
        for definition in sorted(self.manager.registered.values(), key=lambda item: item.proactive_id):
            items.append(
                {
                    "name": definition.proactive_id,
                    "proactive_id": definition.proactive_id,
                    "goal": definition.goal[:240],
                    "goal_truncated": len(definition.goal) > 240,
                    "enabled": definition.enabled,
                    "schedule": {key: value for key, value in definition.schedule.items()
                                 if key in {"cadence", "cron", "run_at_utc", "timezone"}},
                    "next_due_at": self.manager.schedule_engine.next_due_at(definition.proactive_id),
                }
            )
        payload = {"items": items}
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="configured proactive tasks",
            structured=payload,
            llm_text=render_diagnostic_record_for_llm("Configured proactive tasks", payload),
        )

    @capability_action(
        namespace=INTROSPECTION_NAMESPACE,
        scope="module",
        action_name="show",
        guidance=ToolGuidance(
            search_objects=('task', 'tasks', 'job', 'jobs'),
            search_terms=('inspect', 'show', 'get', 'reminder', 'status', 'health', 'latest', 'result', 'results', 'run', 'scheduled', 'automation'),
            purpose="Inspect one proactive task's configuration, schedule, destination and latest execution outcome together.",
            use_when="Inspecting a specific task before modifying or debugging it. No recorded run can mean it never executed or is newly created; completed means the turn finished, not that channel delivery was confirmed.",
            do_not_use_when="Finding task names (use list_proactive_tasks). Browsing multiple executions (use list_proactive_runs).",
            failure_next_steps="If unknown_target, verify the task name with list_proactive_tasks.",
        ),
        aliases=("read_proactive_task",),
        InputModel=ProactiveTaskReadInput,
        metadata={"canonical_path": "intro_proactive_show"},
    )
    def show_task(self, call: IntrospectionCall) -> IntrospectionResult | CapabilityResult:
        target = self._require_proactive_target(call, include_history=False)
        payload = {
            "name": target.proactive_id,
            "proactive_id": target.proactive_id,
            "goal": target.goal,
            "method": target.method,
            "skill_refs": list(target.skill_refs),
            "out_channel_id": target.out_channel_id,
            "out_reply_target": dict(target.out_reply_target),
            "enabled": target.enabled,
            "schedule": dict(target.schedule),
            "next_due_at": target.next_due_at,
            "last_run_at": target.last_run_at,
        }
        latest = self.last_run(call)
        payload.update(dict(latest.structured or {}))
        if isinstance(payload.get("run"), dict):
            payload["last_run_at"] = payload["run"].get("completed_at") or payload["run"].get("started_at")
        payload = inspection_snapshot(payload)
        if latest.status != RuntimeStatus.OK:
            payload["diagnostics"].update(partial=True, unavailable_sections={"latest_run": payload.get("error") or payload.get("reason")})
            return CapabilityResult(status=latest.status, text=latest.text, structured=payload,
                                    llm_text=_task_text("Proactive task", payload),
                                    effect_receipt=EffectReceipt(outcome=EffectOutcome.NONE))
        return IntrospectionResult(
            status=latest.status,
            text="proactive task snapshot",
            structured=payload,
            llm_text=_task_text("Proactive task snapshot", payload),
        )

    def last_run(self, call: IntrospectionCall) -> IntrospectionResult | CapabilityResult:
        target = self._require_proactive_target(call, include_history=False)
        repository = self.manager.repository
        if repository is None:
            payload = {"name": target.proactive_id, "proactive_id": target.proactive_id, "run": None,
                       "history_status": "unavailable", "reason": "Run history repository is not configured; this does not establish that the task has never run."}
            return IntrospectionResult(
                status=RuntimeStatus.OK,
                text="proactive run history unavailable",
                structured=payload,
                llm_text=_task_text("Proactive latest run", payload),
            )
        try:
            run = repository.latest_run(target.proactive_id)
        except Exception as exc:
            return self._history_error(target.proactive_id, exc)
        if run is None:
            payload = {"name": target.proactive_id, "proactive_id": target.proactive_id, "run": None, "history_status": "empty"}
            return IntrospectionResult(
                status=RuntimeStatus.OK,
                text="no durable proactive run record",
                structured=payload,
                llm_text=_task_text("Proactive latest run", payload),
            )
        payload = {"name": target.proactive_id, "proactive_id": target.proactive_id, "run": self._render_run(run), "history_status": "available"}
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="proactive latest run",
            structured=payload,
            llm_text=_task_text("Proactive latest run", payload),
        )

    @capability_action(
        namespace=INTROSPECTION_NAMESPACE,
        scope="module",
        action_name="list_runs",
        guidance=ToolGuidance(search_intents=('list scheduled task execution history', 'list task schedule execution history'),
            search_objects=('run', 'runs'),
            search_terms=('history', 'scheduled', 'automation',),
            purpose="List recent run history for one proactive task.",
            use_when="Debugging a task that keeps failing or checking patterns across multiple runs.",
            do_not_use_when="Just the latest run (use read_proactive_task). Task configuration (use read_proactive_task).",
            failure_next_steps="If unknown_target, verify the task name with list_proactive_tasks.",
        ),
        InputModel=ProactiveTaskRunsInput,
        aliases=("list_proactive_runs",),
        metadata={"canonical_path": "intro_proactive_list_runs"},
    )
    def list_runs(self, call: IntrospectionCall) -> IntrospectionResult | CapabilityResult:
        target = self._require_proactive_target(call, include_history=False)
        repository = self.manager.repository
        if repository is None:
            payload = {"name": target.proactive_id, "proactive_id": target.proactive_id, "items": [],
                       "history_status": "unavailable", "reason": "Run history repository is not configured; this does not establish that the task has never run."}
            return IntrospectionResult(
                status=RuntimeStatus.OK,
                text="proactive run history unavailable",
                structured=payload,
                llm_text=_task_text("Proactive run history", payload),
            )
        limit = max(1, min(50, int(call.args.get("limit") or 10)))
        try:
            items = [self._render_run(item) for item in repository.list_runs(target.proactive_id, limit=limit)]
        except Exception as exc:
            return self._history_error(target.proactive_id, exc)
        payload = {"name": target.proactive_id, "proactive_id": target.proactive_id, "items": items, "history_status": "available" if items else "empty"}
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="proactive run history",
            structured=payload,
            llm_text=_task_text("Proactive run history", payload),
        )

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="module",
        family="management",
        action_name="create",
        guidance=ToolGuidance(
            search_objects=('task', 'tasks'),
            search_terms=('create', 'add', 'update', 'edit', 'schedule', 'scheduled', 'cron', 'automation', 'reminder', 'reminders',),
            purpose="Create or replace a proactive task for future work. New tasks default to this conversation; replacing a task preserves its destination unless specified. An explicit channel uses its unique default destination when no target is supplied.",
            use_when="For one-time reminders, scheduled jobs, recurring reports, periodic checks, or push notifications. For silent jobs, select the null channel when available; do not rely on an invisible model reply. Internal proactive turns without a channel binding can create tasks without output.",
            do_not_use_when="Not for one-shot immediate tasks (handle directly). Changing only the timing of an existing task (use update_proactive_schedule); replacing a whole task definition requires its full goal and configuration.",
            failure_next_steps="Correct invalid schedule/cron syntax; use list_channel_endpoints to verify an output channel name.",
        ),
        InputModel=ProactiveCapabilitiesProactiveIntrospectionProviderCreateInput,
        aliases=("upsert_proactive_task",),
        execution=INDIRECT_LOCAL_WRITE,
    )
    def create(self, call: IntrospectionCall) -> IntrospectionResult:
        proactive_id = str(call.args.get("name") or "").strip()
        goal = str(call.args.get("goal") or "").strip()
        if not proactive_id or not goal:
            return _precondition_failure(
                status=RuntimeStatus.INVALID,
                text="name and goal are required",
                llm_text="name and goal are required",
            )
        skill_refs_raw = call.args.get("skill_refs") or []
        if not isinstance(skill_refs_raw, list):
            return _invalid_result("skill_refs must be an array")
        out_reply_target_raw = call.args.get("out_reply_target") or {}
        if not isinstance(out_reply_target_raw, dict):
            return _invalid_result("out_reply_target must be an object")
        enabled_raw = call.args.get("enabled", True)
        if not isinstance(enabled_raw, bool):
            return _invalid_result("enabled must be a boolean")
        schedule, invalid = _normalize_schedule_argument(call.args.get("schedule"), required=False)
        if invalid is not None:
            return invalid
        requested_channel = str(call.args.get("out_channel_name") or "").strip() or None
        target = dict(out_reply_target_raw)
        existing = self.manager.registered.get(proactive_id)
        if existing is not None and requested_channel is None and not target:
            out_channel_id, target = existing.out_channel_id, dict(existing.out_reply_target)
        elif requested_channel is None and not target and (
            not call.meta.get("turn_id")
            or self._current_delivery_binding(call).get("channel_kind") == SourceKind.PROACTIVE
        ):
            # Scheduled internal turns have a turn_id but a synthetic delivery
            # binding. They retain the same output-less creation workflow.
            out_channel_id = None
        else:
            try:
                out_channel_id, target = self._resolve_destination(
                    call, endpoint_id=requested_channel or (existing.out_channel_id if existing else None),
                    reply_target=target or None,
                )
            except ValueError as exc:
                return _invalid_result(str(exc), structured={"reason": "destination_unresolved"})
        definition = self.manager.create_task(
            proactive_id=proactive_id,
            goal=goal,
            method=str(call.args.get("method") or "").strip(),
            skill_refs=[str(item).strip() for item in skill_refs_raw if str(item).strip()],
            out_channel_id=out_channel_id,
            schedule=schedule,
            out_reply_target=target,
            enabled=enabled_raw,
        )
        self._refresh_capabilities()
        payload = {
            "name": definition.proactive_id,
            "proactive_id": definition.proactive_id,
            "out_channel_id": definition.out_channel_id,
            "out_reply_target": dict(definition.out_reply_target),
            "next_due_at": self.manager.schedule_engine.next_due_at(definition.proactive_id),
        }
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="proactive task created",
            structured=payload,
            llm_text=_task_text("Proactive task created", payload),
        )

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="module",
        family="management",
        action_name="manage_task",
        guidance=ToolGuidance(
            search_intents=('pause scheduled task', 'suspend task schedule', 'resume scheduled task', 'remove scheduled task'),
            search_objects=('task', 'tasks'),
            search_terms=('pause', 'stop', 'suspend', 'resume', 'remove', 'scheduled', 'automation', 'reminder'),
            search_enum_fields=('operation',),
            purpose="Enable, disable or delete an existing proactive task.",
            use_when="Use operation=disable to pause future scheduling while retaining the task and run history; operation=enable resumes scheduling. Use operation=delete to permanently remove the task definition. Pausing does not cancel a run already in progress.",
            do_not_use_when="Creating or replacing a task (use upsert_proactive_task), changing timing (use update_proactive_schedule), or changing output (use set_proactive_destination).",
            failure_next_steps="If NOT_FOUND, verify the name with list_proactive_tasks. Resume a disabled task with operation=enable; deletion cannot be undone through this tool.",
        ),
        aliases=("manage_proactive_task",),
        InputModel=ProactiveCapabilitiesProactiveIntrospectionProviderManageTaskInput,
        execution=INDIRECT_LOCAL_WRITE,
    )
    def manage_task(self, call: IntrospectionCall) -> IntrospectionResult:
        handlers = {"enable": self.enable, "disable": self.disable, "delete": self.delete}
        operation = call.args.get("operation")
        if not isinstance(operation, str) or operation not in handlers:
            return _invalid_result("operation must be enable, disable or delete")
        return handlers[operation](call)

    def delete(self, call: IntrospectionCall) -> IntrospectionResult:
        proactive_id = str(call.args.get("name") or "").strip()
        if not proactive_id:
            return _precondition_failure(
                status=RuntimeStatus.INVALID,
                text="name is required",
                llm_text="name is required",
            )
        if not self.manager.destroy_task(proactive_id):
            return _precondition_failure(
                status=RuntimeStatus.NOT_FOUND,
                text="proactive task not found",
                structured={"proactive_id": proactive_id},
                llm_text="proactive task not found",
            )
        self._refresh_capabilities()
        payload = {"name": proactive_id, "proactive_id": proactive_id}
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="proactive task deleted",
            structured=payload,
            llm_text=render_diagnostic_record_for_llm("Proactive task deleted", payload),
        )

    def enable(self, call: IntrospectionCall) -> IntrospectionResult:
        return self._set_enabled(call, enabled=True)

    def disable(self, call: IntrospectionCall) -> IntrospectionResult:
        return self._set_enabled(call, enabled=False)

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="module",
        family="management",
        action_name="set_destination",
        guidance=ToolGuidance(
            search_objects=('channel', 'target', 'destination'),
            search_terms=('output', 'delivery', 'route', 'routing', 'chat', 'thread', 'scheduled', 'automation'),
            search_intents=('change scheduled task output channel or chat', 'clear a scheduled task output destination'),
            purpose="Set a proactive task's output destination: change its channel and target together, change only its target, or explicitly clear output.",
            use_when="Moving scheduled output to another endpoint, chat or thread. The channel name 'null' discards output for silent jobs when available; JSON null clears channel and target. Omit channel to retain it. An explicit channel with no target resolves the current/default destination without inheriting the old target. An empty target object clears only the target.",
            do_not_use_when="Changing task timing (use update_proactive_schedule). Sending a message immediately (use send_channel_message).",
            failure_next_steps="Verify the task with list_proactive_tasks and the endpoint with list_channel_endpoints. Supply a known target if no unambiguous destination exists; failed validation leaves the task unchanged.",
        ),
        InputModel=ProactiveCapabilitiesProactiveIntrospectionProviderSetDestinationInput,
        aliases=("set_proactive_destination",),
        execution=INDIRECT_LOCAL_WRITE,
    )
    def set_destination(self, call: IntrospectionCall) -> IntrospectionResult:
        proactive_id = str(call.args.get("name") or "").strip()
        if not proactive_id:
            return _invalid_result("name is required")
        existing = self.manager.registered.get(proactive_id)
        if existing is None:
            return _precondition_failure(
                status=RuntimeStatus.NOT_FOUND,
                text="proactive task not found",
                structured={"proactive_id": proactive_id},
                llm_text="proactive task not found",
            )
        has_channel = "out_channel_name" in call.args
        has_target = "out_reply_target" in call.args
        if not has_channel and not has_target:
            return _invalid_result("Supply out_channel_name or out_reply_target; explicit out_channel_name=null clears output")
        raw_channel = call.args.get("out_channel_name")
        raw_target = call.args.get("out_reply_target")
        if has_target and not isinstance(raw_target, dict):
            return _invalid_result("out_reply_target must be an object; use {} to clear only the target")
        if has_channel and raw_channel is not None and (not isinstance(raw_channel, str) or not raw_channel.strip()):
            return _invalid_result("out_channel_name must be a non-empty endpoint name or null to clear output")
        if has_channel and raw_channel is None:
            if raw_target:
                return _invalid_result("Cannot set a target while clearing the output channel")
            out_channel_id, target = None, {}
        else:
            out_channel_id = raw_channel.strip() if has_channel else existing.out_channel_id
            if not out_channel_id:
                return _invalid_result("The task has no output channel; supply out_channel_name with the target")
            try:
                out_channel_id, target = self._resolve_destination(
                    call, endpoint_id=out_channel_id,
                    reply_target=raw_target if has_target else None,
                    allow_empty_target=has_target and not raw_target,
                )
            except ValueError as exc:
                return _invalid_result(str(exc), structured={"reason": "destination_unresolved"})
        updated = self.manager.set_output_destination(proactive_id, out_channel_id, target)
        if updated is None:
            return _precondition_failure(
                status=RuntimeStatus.NOT_FOUND, text="proactive task not found",
                structured={"proactive_id": proactive_id}, llm_text="proactive task not found",
            )
        self._refresh_capabilities()
        payload = {
            "name": proactive_id,
            "proactive_id": proactive_id,
            "out_channel_id": updated.out_channel_id,
            "out_reply_target": dict(updated.out_reply_target),
        }
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="proactive output destination updated",
            structured=payload,
            llm_text=_task_text("Proactive output destination updated", payload),
        )

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="module",
        family="management",
        action_name="update_schedule",
        guidance=ToolGuidance(search_intents=('update scheduled task execution time', 'change recurring task timetable'),
            search_objects=('schedule', 'schedules'),
            search_terms=('reschedule', 'cron', 'once', 'recurrence', 'timing', 'task', 'tasks', 'scheduled'),
            purpose="Update the schedule (cron, once, manual) for a proactive task.",
            use_when="Changing when a task fires — switching from manual to cron, updating cron expression, or setting a one-time trigger.",
            do_not_use_when="Changing output destination (use set_proactive_destination). Creating a new task (use upsert_proactive_task).",
            failure_next_steps="If NOT_FOUND, verify the task name with list_proactive_tasks. If schedule invalid, check cron syntax or run_at_utc format.",
        ),
        InputModel=ProactiveCapabilitiesProactiveIntrospectionProviderUpdateScheduleInput,
        aliases=("update_proactive_schedule",),
        execution=INDIRECT_LOCAL_WRITE,
    )
    def update_schedule(self, call: IntrospectionCall) -> IntrospectionResult:
        proactive_id = str(call.args.get("name") or "").strip()
        schedule = call.args.get("schedule")
        if not proactive_id:
            return _precondition_failure(
                status=RuntimeStatus.INVALID,
                text="name is required",
                llm_text="name is required",
            )
        normalized_schedule, invalid = _normalize_schedule_argument(schedule, required=True)
        if invalid is not None:
            return invalid
        updated = self.manager.update_schedule(proactive_id, normalized_schedule)
        if updated is None:
            return _precondition_failure(
                status=RuntimeStatus.NOT_FOUND,
                text="proactive task not found",
                structured={"proactive_id": proactive_id},
                llm_text="proactive task not found",
            )
        self._refresh_capabilities()
        payload = {"name": proactive_id, "proactive_id": proactive_id, "next_due_at": self.manager.schedule_engine.next_due_at(proactive_id)}
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="proactive schedule updated",
            structured=payload,
            llm_text=render_diagnostic_record_for_llm("Proactive schedule updated", payload),
        )

    def _set_enabled(self, call: IntrospectionCall, *, enabled: bool) -> IntrospectionResult:
        proactive_id = str(call.args.get("name") or "").strip()
        if not proactive_id:
            return _precondition_failure(
                status=RuntimeStatus.INVALID,
                text="name is required",
                llm_text="name is required",
            )
        updated = self.manager.set_enabled(proactive_id, enabled)
        if updated is None:
            return _precondition_failure(
                status=RuntimeStatus.NOT_FOUND,
                text="proactive task not found",
                structured={"proactive_id": proactive_id},
                llm_text="proactive task not found",
            )
        self._refresh_capabilities()
        payload = {
            "name": proactive_id,
            "proactive_id": proactive_id,
            "enabled": updated.enabled,
            "next_due_at": self.manager.schedule_engine.next_due_at(proactive_id),
        }
        return IntrospectionResult(
            status=RuntimeStatus.OK,
            text="proactive task enabled" if enabled else "proactive task disabled",
            structured=payload,
            llm_text=render_diagnostic_record_for_llm("Proactive state updated", payload),
        )

    def _require_proactive_target(self, call: IntrospectionCall, *, include_history: bool = True) -> ProactiveTarget:
        proactive_id = str(call.args.get("name") or call.args.get("target_id") or "").strip()
        targets = self.iter_proactive_tasks(include_history=include_history)
        for target in targets:
            if target.proactive_id == proactive_id:
                return target
        raise ToolRejectedError(
            f"Proactive task not found: {proactive_id!r}.", error_code="unknown_target",
            details={"available_names": [target.proactive_id for target in targets]},
            affordances=[ToolAffordance(tool="list_proactive_tasks", arguments={},
                reason="Find a current proactive task name before retrying.")],
        )

    def _last_run_at_for(self, proactive_id: str) -> str | None:
        repository = self.manager.repository
        if repository is None:
            return None
        latest = repository.latest_run(proactive_id)
        if latest is None:
            return None
        return latest.completed_at or latest.started_at

    def _history_error(self, proactive_id: str, exc: Exception) -> CapabilityResult:
        payload = {"proactive_id": proactive_id, "history_status": "unavailable",
                   "error_code": "proactive_history_read_failed", "error": exception_reason(exc)}
        return CapabilityResult(status=RuntimeStatus.ERROR, text="proactive run history could not be read",
            structured=payload, llm_text=render_diagnostic_record_for_llm("Proactive history read failed", payload),
            effect_receipt=EffectReceipt(outcome=EffectOutcome.NONE))

    def _render_run(self, run) -> dict[str, object]:
        return {
            "proactive_run_id": run.proactive_run_id,
            "proactive_id": run.proactive_id,
            "trigger_kind": run.trigger_kind,
            "status": run.status,
            "completion_scope": "workflow_execution" if run.trigger_metadata.get("background_protocol") else "turn_execution",
            "delivery_confirmation": "not_recorded",
            "trigger_metadata": dict(run.trigger_metadata or {}),
            "turn_id": run.turn_id,
            "output_summary": run.output_summary,
            "error_text": run.error_text,
            "started_at": run.started_at,
            "completed_at": run.completed_at,
        }

    def _refresh_capabilities(self) -> None:
        if self.refresh_capabilities is None:
            return
        self.refresh_capabilities()


def _normalize_schedule_argument(raw: object, *, required: bool) -> tuple[dict[str, object], IntrospectionResult | None]:
    if raw is None:
        if required:
            return {}, _invalid_schedule_result("schedule is required")
        return {"cadence": "manual", "timezone": "UTC"}, None
    if not isinstance(raw, dict):
        return {}, _invalid_schedule_result("schedule must be an object")

    unknown = set(raw) - {"cadence", "timezone", "cron", "run_at_utc"}
    if unknown:
        return {}, _invalid_schedule_result("Unknown schedule fields: " + ", ".join(sorted(unknown)))
    for key, value in raw.items():
        if not isinstance(value, str) or not value.strip():
            return {}, _invalid_schedule_result(f"schedule.{key} must be a non-empty string")
    if "cadence" not in raw and ({"cron", "run_at_utc"} & set(raw)):
        return {}, _invalid_schedule_result("schedule.cadence is required when cron or run_at_utc is supplied")

    cadence = str(raw.get("cadence", "manual")).strip().lower()
    if cadence not in _PROACTIVE_SCHEDULE_CADENCES:
        return {}, _invalid_schedule_result(
            "schedule.cadence must be manual, cron, or once",
            structured={"cadence": cadence},
        )

    allowed = {"cadence", "timezone"} | ({"cron"} if cadence == "cron" else {"run_at_utc"} if cadence == "once" else set())
    incompatible = set(raw) - allowed
    if incompatible:
        return {}, _invalid_schedule_result(
            f"Fields incompatible with schedule.cadence={cadence}: " + ", ".join(sorted(incompatible))
        )

    timezone_name = str(raw.get("timezone") or "UTC").strip() or "UTC"
    try:
        timezone_info = ZoneInfo(timezone_name)
    except (ZoneInfoNotFoundError, ValueError):
        return {}, _invalid_schedule_result(
            "schedule.timezone must be a valid IANA timezone",
            structured={"timezone": timezone_name},
        )

    normalized: dict[str, object] = {"cadence": cadence, "timezone": timezone_name}
    if cadence == "manual":
        return normalized, None

    if cadence == "cron":
        cron_expr = str(raw.get("cron") or "").strip()
        if not cron_expr:
            return {}, _invalid_schedule_result("schedule.cron is required when cadence is cron")
        if len(cron_expr.split()) != 5:
            return {}, _invalid_schedule_result("schedule.cron must be a valid 5-field cron expression")
        try:
            import croniter

            croniter.croniter(cron_expr, datetime.now(timezone_info))
        except Exception:
            return {}, _invalid_schedule_result(
                "schedule.cron must be a valid 5-field cron expression",
                structured={"cron": cron_expr},
            )
        normalized["cron"] = cron_expr
        return normalized, None

    run_at_raw = str(raw.get("run_at_utc") or "").strip()
    if not run_at_raw:
        return {}, _invalid_schedule_result("schedule.run_at_utc is required when cadence is once")
    try:
        parsed = datetime.fromisoformat(run_at_raw.replace("Z", "+00:00"))
    except ValueError:
        return {}, _invalid_schedule_result(
            "schedule.run_at_utc must be an ISO datetime",
            structured={"run_at_utc": run_at_raw},
        )
    if parsed.tzinfo is None:
        parsed = parsed.replace(tzinfo=timezone_info)
    target = parsed.astimezone(timezone.utc)
    if target <= datetime.now(timezone.utc):
        return {}, _invalid_schedule_result(
            "schedule.run_at_utc must be in the future",
            structured={"run_at_utc": run_at_raw},
        )
    normalized["run_at_utc"] = target.isoformat()
    return normalized, None


def _invalid_schedule_result(text: str, *, structured: dict[str, object] | None = None) -> IntrospectionResult:
    return _invalid_result("Task parameter error: " + text, structured=structured)


def _invalid_result(text: str, *, structured: dict[str, object] | None = None) -> IntrospectionResult:
    return _precondition_failure(
        status=RuntimeStatus.INVALID,
        text=text,
        structured=dict(structured or {}),
        llm_text=text,
    )


def inspect_proactive(provider: ProactiveIntrospectionProvider) -> ProactiveSnapshot:
    repository = provider.manager.repository
    return ProactiveSnapshot(
        registered_proactive_tasks=len(provider.manager.registered),
        pending_triggers=len(provider.manager.pending_triggers),
        triggered_runs=repository.run_count() if repository is not None else 0,
        mounted=provider.mounted,
        degraded=provider.degraded,
    )


def register_with_core(
    context: MainContext,
    manager: ProactiveManager,
) -> ModuleHandle:
    from pal.proactive.background_dispatch import BackgroundScheduleSource, BackgroundScheduleHandler

    def refresh_capabilities() -> None:
        handle = context.module_registry.get(PROACTIVE_MODULE_ID)
        if handle is None or not handle.mounted:
            return
        context.withdraw_module_capabilities(handle)
        context.publish_module_capabilities(handle)

    manager.on_change = refresh_capabilities
    provider = ProactiveIntrospectionProvider(manager=manager, refresh_capabilities=refresh_capabilities, context=context)
    from pal.control.runtime_contracts import CORE_CONTROL

    host = context.port_registry.observe(CORE_CONTROL)
    timers = host.current.open_timer_scope()
    manager.on_ready = host.current.notify_ready

    def cleanup_callbacks() -> None:
        manager.on_ready = None
        manager.on_change = None

    # Definition-only managers have no execution authority. Production always
    # supplies the durable repository, and there is no resident-turn fallback.
    source = BackgroundScheduleSource(manager=manager, timers=timers) if manager.repository is not None else None
    event_handler = BackgroundScheduleHandler(repository=manager.repository) if manager.repository is not None else None
    handle = ModuleHandle(
        module_id=PROACTIVE_MODULE_ID,
        tier=MODULE_TIER_DETACHABLE,
        detachable=True,
        introspection_provider=provider,
        event_sources=[source] if source is not None else [],
        timer_scope=timers,
        cleanup_callbacks=[cleanup_callbacks],
        shutdown_async=event_handler.shutdown if event_handler is not None else None,
        event_handlers={EventKind.PROACTIVE_TRIGGER: [event_handler]} if event_handler is not None else {},
        ports={"proactive_manager": manager,
               "silent_once_scheduler": manager},
        port_contracts=(SILENT_ONCE_SCHEDULER,),
    )
    context.register_module(handle)
    if source is not None and event_handler is not None:
        context.event_source_registry.attach(PROACTIVE_MODULE_ID, source)
        context.event_handler_registry.register(EventKind.PROACTIVE_TRIGGER, event_handler, owner=handle, module_id=PROACTIVE_MODULE_ID)
    return handle


def _precondition_failure(
    *, status: str, text: str, llm_text: str, structured: dict | None = None,
) -> CapabilityResult:
    return CapabilityResult(
        status=status,
        text=text,
        llm_text=llm_text,
        structured={**dict(structured or {}), "kind": "rejected", "retry": "correct_input"},
        effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED),
    )
