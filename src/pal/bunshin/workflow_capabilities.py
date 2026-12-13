from __future__ import annotations

from pal.execution.tool_semantics import (
    INDIRECT_CONTROL,
    INDIRECT_LOCAL_READ,
    INDIRECT_LOCAL_WRITE,
    INDIRECT_UNSAFE_LOCAL_WRITE,
)
from pal.execution.tool_facade import EffectOutcome, EffectReceipt, ToolGuidance

from pal.execution.generated_tool_models import (
    BunshinCapabilitiesBunshinPublicProviderAnswerQuestionInput,
    BunshinCapabilitiesBunshinPublicProviderControlWorkflowInput,
    BunshinCapabilitiesBunshinPublicProviderReadInput,
    BunshinCapabilitiesBunshinPublicProviderResolveTriageInput,
    BunshinCapabilitiesBunshinPublicProviderRestartExecutionInput,
    BunshinCapabilitiesBunshinPublicProviderSearchInput,
    BunshinCapabilitiesBunshinPublicProviderStatusInput,
    BunshinCapabilitiesBunshinPublicProviderSubmitArtifactInput,
)

from dataclasses import dataclass, replace
from pathlib import Path
from typing import TYPE_CHECKING, Any, Callable, Literal

from pydantic import Field

from pal.execution.contracts import CapabilityCall, CapabilityResult
from pal.execution.tool_facade import StrictToolModel, ToolGuidance
from pal.execution.tool_semantics import DIRECT_CONTROL
from pal.bunshin.workflow_operations import apply_workflow_write
from pal.bunshin.workflow_queries import ManagerWorkflowQueries
from pal.foundation.diagnostics import exception_reason
from pal.foundation.sidecar import SidecarRpcError
from pal.shared import (
    INTROSPECTION_NAMESPACE,
    OPERATION_NAMESPACE,
    IntrospectionCall,
    IntrospectionResult,
    RuntimeStatus,
    capability_action,
    capability_node,
)
from pal.shared.result_rendering import render_diagnostic_record_for_llm, render_titled_structured_for_llm

if TYPE_CHECKING:
    from pal.bunshin.service import BunshinWorkflowService
    from pal.core.main_context import MainContext


BUNSHIN_START_WORKFLOW_PURPOSE = (
    "Start one durable Bunshin workflow from the complete, lossless authoritative task specification and bind its "
    "future delivery to the channel that owns the current turn."
)

BUNSHIN_START_WORKFLOW_GUIDANCE = ToolGuidance(
    search_domain="bunshin",
    search_domain_description="Delegate, track and review multi-step workflows.",
    search_enum_fields=("operation", "execution_mode"),
    search_objects=('workflow', 'workflows'),
    search_terms=('create', 'launch', 'delegate', 'task', 'tasks', 'project',),
    purpose=BUNSHIN_START_WORKFLOW_PURPOSE,
    use_when=(
        "Use when the requested work is identity-light executor work: a medium-to-large or long-running project, work "
        "that benefits from architect/coder/verifier gates, or sandboxed changes and investigation delegated to Bunshin. "
        "Select execution_mode=direct for a clear task or agreed plan; use planned when architecture design is needed. "
        "Direct supports general and software_engineering new_requirement workflows: it skips Architect and Architect Reviewer, "
        "and gives Executor and any configured Verifier the same complete task and frozen source inputs in an isolated repository workspace. For recurring general work, select workspace.kind=managed_git to keep a semantic Task directory. "
        "For ordinary delegated work or research, use profile=general.generic, execution_mode=direct, and managed_git. "
        "General Direct defaults to result_recipient=resident: Pal can read or wait for the result with read_bunshin_task_result, "
        "or receive it at the next ordinary user turn without a channel push. Set result_recipient=channel only when the "
        "user wants the result delivered directly to the current channel. "
        "Choose by identity binding and task nature, not by prose length or step count. Reuse known skill contracts, "
        "discovery results, and the user's existing approval for this workflow. Use search_skills only when relevant "
        "manuals still need discovery; man_tool is needed only for missing contract information. For newly selected "
        "manuals without approval, ask whether to provide them and wait; pass only explicitly approved names in "
        "skill_refs. Supply the profile, goal, workspace, and complete task specification as described by their fields. "
        "The short goal and title are routing metadata only and cannot substitute for the full task specification. "
        "When the user specifies models for this workflow, set role_endpoints to the enabled endpoint IDs from inspect_llm. "
        "Do not temporarily edit shared Profile defaults or switch the resident endpoint to select workflow models. "
        "To recover an unapproved plan after its cancellation settles, supply the same task and restart_cancelled_plan=true."
    ),
    do_not_use_when=(
        "Do not use for work strongly bound to Pal's relationship with the user, including conversation, Q&A, "
        "check-ins, quizzes, or personal technical discussion. A delegated repository investigation can use direct mode. "
        "Do not inspect or implement a delegated target concurrently in the foreground. After acceptance, do not poll status or create "
        "a proactive polling task. Clarification and review use callbacks; final results follow result_recipient. "
        "Read or briefly wait for an internal result when the current conversation needs it."
    ),
    failure_next_steps=(
        "Correct invalid task, profile, workspace, operation, artifact, or approved skill input. If creation may have "
        "succeeded, reconcile with read_bunshin_task_status before retrying; do not start a duplicate workflow."
    ),
)


class BunshinStartWorkflowWorkspace(StrictToolModel):
    kind: Literal["new_project", "existing_repo", "managed_git"] = Field(
        description=(
            "Required workspace intent. Use new_project when Pal should create a "
            "missing repo_path; use existing_repo only when repo_path already exists. Use managed_git for a General Direct Task whose files persist across workflows; the Task title determines its workspace."
        ),
    )
    repo_path: str | None = Field(
        default=None,
        description=(
            "Exact project repository the workflow may inspect and modify. Bind the "
            "narrowest repository that owns the deliverable; never pass a parent "
            "container merely because it also contains requirements, benchmark "
            "comparators, or sibling implementations. Those inputs must remain "
            "outside the worker workspace and be supplied explicitly when relevant."
        ),
    )
    repo_root: str | None = Field(
        default=None,
        description=(
            "Legacy fallback when repo_path is omitted or blank; prefer repo_path and do not supply both. It is not "
            "a broader search root and must identify the same exact project repository."
        ),
    )
    primary_language: str | None = None


class BackgroundResultInput(StrictToolModel):
    task: str
    wait_seconds: float = Field(default=0, ge=0, le=60)


class ExternalProductInput(StrictToolModel):
    workflow_id: str | None = Field(default=None, description="Optional exact workflow ID from current context. Omit when using the waiting node or plan revision.")
    node_run_id: str = Field(description="Exact node or plan revision ID returned by waiting_for_external_product in workflow status.")
    generation: int = Field(description="Current generation from the same external product wait record.")
    submission_id: str = Field(description="Choose a stable unique submission identity once; reuse the exact ID returned by this tool for retries.")
    target: Literal["node", "plan"] = "node"
    repository: str | None = None
    artifact: str | None = None
    commit_sha: str | None = None
    result_text: str | None = None
    next_steps: list[str] | None = None
    deliverable_paths: list[str] | None = None


class BunshinCapabilitiesBunshinPublicProviderStartWorkflowInput(StrictToolModel):
    """Reloadable public contract for starting one Bunshin workflow."""

    task: str | None = Field(
        default=None,
        description="Existing actor-owned active Task title; omit profile/workspace when supplied. Otherwise provide profile and workspace to create or reuse a Task.",
    )
    restart_cancelled_plan: bool = Field(
        default=False,
        description="With the same Task title, start fresh planning from its cancelled, unapproved plan. Reuse its goal, durable task ledger and explicit role_endpoints. Optionally supply a new role_endpoints map ({} clears overrides); omit other workflow inputs.",
    )
    title: str | None = None
    profile: str | None = Field(
        default=None,
        description=(
            "Canonical Task profile, such as software_engineering.v2_coder, "
            "general.generic (ordinary background tasks), or lifestyle.nutritionist. Required when task is omitted and immutable after "
            "Task creation."
        ),
    )
    execution_mode: Literal["planned", "direct"] = Field(
        default="planned", description="Direct uses an externally supplied task plan and one repository execution cycle. General Direct defaults to no independent verifier; software engineering retains its verifier. Planned designs and reviews contracts first. In task_spec, deliverable_paths lists repository-relative files that must be delivered.",
    )
    result_recipient: Literal["resident", "channel"] | None = Field(
        default=None,
        description="Final result audience. General Direct defaults to resident (internal handoff to Pal; no channel push). Choose channel for direct delivery to the user. Other workflow types retain channel delivery. Approval and clarification still use the Task route.",
    )
    memory_policy: Literal["enabled", "disabled"] | None = None
    role_overrides: dict[str, str | None] | None = Field(default=None, description="Override role profiles; null verifier/reviewer skips independent verification/review. Null executor requires an external product.")
    role_endpoints: dict[str, str] | None = Field(
        default=None,
        description="Workflow-local LLM endpoint IDs from inspect_llm, keyed by architect, reviewer, implementation (Coder/Executor), or verifier. Overrides only the selected role's model, not its Profile. Omitted roles retain their Profile default or inherit the active resident endpoint. Planned and Direct are supported; a null/unbound role cannot have an endpoint.",
    )
    operation: Literal[
        "new_requirement",
        "execute_trusted",
        "review_then_execute",
        "standalone_review",
        "review_and_repair",
    ] = Field(default="new_requirement", description="new_requirement requires nonempty goal and task_spec or task_spec_file unless restart_cancelled_plan=true. Other operations require artifact and forbid task_spec/task_spec_file. execute_trusted requires trusted architecture; software review_and_repair requires a ContractArtifact with one implementation module.")
    goal: str | None = Field(
        default=None,
        description=(
            "Short routing objective only. It cannot substitute for, summarize, or carry "
            "the authoritative requirements. Supply those in task_spec or task_spec_file, "
            "or use restart_cancelled_plan to reuse the durable ledger."
        ),
    )
    workspace: BunshinStartWorkflowWorkspace | None = Field(default=None, description="Required when task is omitted; omit for an existing task.")
    task_spec: dict[str, Any] | None = Field(
        default=None,
        description=(
            "Complete, lossless task specification for new_requirement. This becomes "
            "task.yaml.original in the immutable ledger. For conversation requirements, put "
            "the exact text in authoritative_text. Do not summarize, paraphrase, normalize, "
            "reinterpret, or omit examples. Preserve exact leading and trailing whitespace, "
            "including every final newline. For a local requirement file, use task_spec_file "
            "instead of copying its content; this object may supply additional structured fields, "
            "but authoritative_text and authoritative_source are then harness-owned. Later "
            "user-authorized changes are append-only revisions."
        ),
        json_schema_extra={
            "examples": [
                {
                    "authoritative_text": (
                        "# Complete requirement\n\n"
                        "Preserve every example exactly, including `0000 / 0248 / 69`.\n\n"
                    )
                }
            ]
        },
    )
    task_spec_file: str | None = Field(
        default=None,
        description=(
            "Absolute path to a local UTF-8 requirement file for new_requirement. The harness reads it once, "
            "preserves exact text and line endings in the immutable task ledger, and records its source digest. "
            "The file may be outside the worker repository; it does not widen workspace access. Do not also "
            "supply task_spec.authoritative_text or task_spec.authoritative_source. No foreground read is required."
        ),
    )
    skill_refs: list[str] | None = Field(
        default=None,
        description=(
            "Exact active Pal skill names already known or discovered with search_skills that the user explicitly approved for this "
            "workflow. The Manager injects their manuals as user-side system reminders "
            "when each logical role session is first spawned."
        ),
    )
    constraints: list[Any] | None = Field(
        default=None,
        description=(
            "Optional machine/environment constraints for execution and fingerprinting. "
            "Product-visible obligations belong in task_spec; Bunshin orchestration policy "
            "belongs to the family binding."
        ),
    )
    approved_evidence: list[Any] | None = Field(
        default=None,
        description=(
            "Already-approved evidence entries used when research_mode=none; source_kind "
            "must be approved, user_supplied, or input_artifact."
        ),
    )
    references: list[Any] | None = None
    research_mode: Literal["none", "local_only", "external_allowed"] = Field(default="local_only", description="Use external_allowed when the task requires internet research; local_only and none do not grant web tools.")
    artifact: str | None = Field(
        default=None,
        description="Natural-language name previously given to submit_bunshin_artifact.",
    )


class BunshinCapabilitiesBunshinPublicProviderSubmitHumanDecisionInput(StrictToolModel):
    """Reloadable public contract for the architecture human-review decision."""

    task: str | None = Field(
        default=None,
        description="Human-readable Task title. Required when more than one active Task exists.",
    )
    decision: Literal["accept", "edit", "reject"]
    edit_instruction: str | None = Field(
        default=None,
        description=(
            "Required only for decision=edit; omit for accept/reject. Correct only architecture drift from the "
            "already pinned task; new requirements or preferences must use normal Pal "
            "communication and a new workflow revision."
        ),
    )


class BunshinCapabilitiesBunshinPublicProviderRebindTaskDeliveryInput(StrictToolModel):
    """Public semantic address for changing only a Task's reply target."""

    task: str = Field(description="Exact human-readable Task title.")
    channel_name: str = Field(
        description=(
            "Enabled channel endpoint name returned by list_channel_endpoints that should receive future Task notifications. "
            "Provider-specific reply-target fields are Manager-owned and are not accepted."
        )
    )


@capability_node(
    namespace=INTROSPECTION_NAMESPACE,
    scope="bunshin_workflow",
    path_module_id="bunshin_workflow",
    kind="module",
    source="builtin:bunshin",
    target_kind="workflow",
)
@capability_node(
    namespace=INTROSPECTION_NAMESPACE,
    scope="bunshin_task",
    path_module_id="bunshin_task",
    kind="module",
    source="builtin:bunshin",
    target_kind="task",
)
@capability_node(
    namespace=INTROSPECTION_NAMESPACE,
    scope="bunshin_catalog",
    path_module_id="bunshin_catalog",
    kind="module",
    source="builtin:bunshin",
    target_kind="catalog",
)
@capability_node(
    namespace=OPERATION_NAMESPACE,
    scope="bunshin_catalog",
    path_module_id="bunshin_catalog",
    kind="module",
    source="builtin:bunshin",
    target_kind="catalog",
)
@capability_node(
    namespace=OPERATION_NAMESPACE,
    scope="bunshin",
    kind="module",
    source="builtin:bunshin",
    target_kind="module",
)
@dataclass
class BunshinPublicProvider:
    runtime_root: Path
    context: MainContext | None = None
    wake_manager: Callable[[], None] | None = None
    manager_request: Callable[[str, dict[str, Any] | None], dict[str, Any]] | None = None
    capture_delivery: Callable[[str], dict[str, Any]] | None = None
    capture_destination: Callable[[str, str], dict[str, Any]] | None = None
    submit_workflow: Callable[[dict[str, Any]], CapabilityResult] | None = None
    submit_operation: Callable[[str, dict[str, Any], str], CapabilityResult] | None = None
    manager_queries: ManagerWorkflowQueries | None = None

    def _write_failure(self, title: str, exc: Exception) -> CapabilityResult:
        invalid = isinstance(exc, ValueError)
        if self.submit_operation is None:
            return _invalid(title, exc) if invalid else _error(title, exc)
        return CapabilityResult(
            status=RuntimeStatus.INVALID if invalid else RuntimeStatus.ERROR, text=title, llm_text=title,
            structured={"kind": "rejected", "retry": "correct_input" if invalid else "do_not_retry"},
            effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED),
        )

    def _write(self, method: str, request: dict[str, Any], title: str) -> CapabilityResult:
        if self.submit_operation is not None:
            return self.submit_operation(method, request, title)
        if isinstance(self.service, ManagerWorkflowQueries):
            raise RuntimeError("Manager write port is unavailable")
        payload = apply_workflow_write(self.service, method, request)
        if method not in {"archive_workflow", "submit_artifact"}:
            self._wake()
        result = _public_result(title, payload)
        if method == "archive_workflow" and payload.get("already_archived"):
            return replace(result, effect_receipt=EffectReceipt(outcome=EffectOutcome.NONE, receipt={"already_archived": True}))
        return result

    def __post_init__(self) -> None:
        self.service: BunshinWorkflowService | ManagerWorkflowQueries
        if self.manager_queries is not None:
            self.service = self.manager_queries
        else:
            from pal.bunshin.service import BunshinWorkflowService
            self.service = BunshinWorkflowService(Path(self.runtime_root))

    @capability_action(
        namespace=INTROSPECTION_NAMESPACE,
        scope="bunshin_catalog",
        action_name="read",
        guidance=ToolGuidance(
            search_objects=('catalog', 'catalogs'),
            search_terms=('list', 'inspect', 'profiles', 'families',),
            purpose="Read the effective Bunshin profile/family catalog from the sidecar.",
            use_when="Checking available Bunshin profiles and families before starting a workflow.",
            do_not_use_when="Starting a workflow (use start_bunshin_workflow). Checking task status (use read_bunshin_task_status).",
            failure_next_steps="If sidecar not responding, check list_plugins for the bunshin plugin attach status.",
        ),
        InputModel=BunshinCapabilitiesBunshinPublicProviderReadInput,
        aliases=("read_bunshin_catalog",),
    )
    def read_catalog(self, call: IntrospectionCall) -> IntrospectionResult:
        try:
            payload = self._request_manager("catalog_snapshot", dict(call.args or {}))
            return IntrospectionResult(
                status=RuntimeStatus.OK,
                text="bunshin catalog",
                structured=payload,
                llm_text=render_titled_structured_for_llm("Bunshin catalog", payload),
            )
        except Exception as exc:
            payload = _exception_payload(exc)
            return IntrospectionResult(
                status=RuntimeStatus.ERROR,
                text="bunshin catalog read failed",
                structured=payload,
                llm_text=render_diagnostic_record_for_llm("Bunshin catalog read failed", payload),
            )

    # Configuration maintenance is exposed through the official Pal CLI.
    def set_profile_override(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, _channel = self._actor_and_channel(call)
            args = dict(call.args or {})
            changes = dict(args.get("changes") or {})
            if "preferred_endpoint_name" in changes:
                changes["preferred_endpoint_id"] = changes.pop("preferred_endpoint_name")
            args["changes"] = changes
            payload = self._request_manager(
                "catalog_set_profile_override",
                {**args, "actor": actor},
            )
            return _public_result("bunshin profile override updated", payload)
        except Exception as exc:
            return _error("bunshin profile override failed", exc)

    # Configuration maintenance is exposed through the official Pal CLI.
    def reset_profile_override(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, _channel = self._actor_and_channel(call)
            payload = self._request_manager(
                "catalog_reset_profile_override",
                {"profile": str(call.args.get("profile") or ""), "actor": actor},
            )
            return _public_result("bunshin profile override reset", payload)
        except Exception as exc:
            return _error("bunshin profile override reset failed", exc)

    # Configuration maintenance is exposed through the official Pal CLI.
    def set_family_override(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, _channel = self._actor_and_channel(call)
            payload = self._request_manager(
                "catalog_set_family_override",
                {**dict(call.args or {}), "actor": actor},
            )
            return _public_result("bunshin family override updated", payload)
        except Exception as exc:
            return _error("bunshin family override failed", exc)

    # Configuration maintenance is exposed through the official Pal CLI.
    def reset_family_override(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, _channel = self._actor_and_channel(call)
            payload = self._request_manager(
                "catalog_reset_family_override",
                {"family": str(call.args.get("family") or ""), "actor": actor},
            )
            return _public_result("bunshin family override reset", payload)
        except Exception as exc:
            return _error("bunshin family override reset failed", exc)

    # Configuration maintenance is exposed through the official Pal CLI.
    def refresh_catalog(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, _channel = self._actor_and_channel(call)
            payload = self._request_manager("catalog_refresh", {"actor": actor})
            return _public_result("bunshin catalog refreshed", payload)
        except Exception as exc:
            return _error("bunshin catalog refresh failed", exc)

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="bunshin", action_name="submit_external_product",
        InputModel=ExternalProductInput, aliases=("submit_bunshin_external_product",),
        guidance=ToolGuidance(purpose="Import an external plan or real Git commit into a waiting Bunshin workflow.",
            search_objects=("product", "products", "plan", "plans", "commit", "commits", "workflow", "workflows"),
            use_when="The bound external planner or executor has completed its product.",
            do_not_use_when="A Bunshin worker is still responsible for production.",
            failure_next_steps="Inspect the workflow and current generation before retrying."),
        execution=INDIRECT_CONTROL,
    )
    def submit_external_product(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, _ = self._actor_and_channel(call)
            args = {**dict(call.args or {}), "actor": actor}
            if not args.get("workflow_id"):
                args["workflow_id"] = self.service.external_product_workflow(
                    target=str(args.get("target") or "node"), node_run_id=str(args["node_run_id"]), actor=actor,
                )
            if args.get("target") == "plan":
                args["artifact_ref"] = self.service.resolve_artifact_name(name=str(args.get("artifact") or ""), actor=actor)
            if self.submit_operation is not None:
                return self.submit_operation("submit_external_product", args, "external product imported")
            return _public_result("external product imported", self._request_manager("submit_external_product", args))
        except Exception as exc:
            return self._write_failure("external product import failed", exc)

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="bunshin",
        action_name="start_workflow",
        InputModel=BunshinCapabilitiesBunshinPublicProviderStartWorkflowInput,
        aliases=("start_bunshin_workflow",),
        guidance=BUNSHIN_START_WORKFLOW_GUIDANCE,
        execution=DIRECT_CONTROL,
    )
    def start_workflow(self, call: CapabilityCall) -> CapabilityResult:
        try:
            binding = self._capture_delivery_binding(call)
            actor = str(call.meta.get("actor_id") or call.meta.get("persona_id") or "pal")
            channel = str(binding.get("channel_id") or "local")
            args = dict(call.args or {})
            task_selector = str(args.pop("task", "") or "").strip()
            artifact_name = str(args.pop("artifact", "") or "").strip()
            args["skill_refs"] = _dedupe_strings(args.get("skill_refs"))
            if task_selector:
                args["task_id"] = self.service.resolve_task_selector(selector=task_selector, actor=actor)
            if artifact_name:
                args["artifact_ref"] = self.service.resolve_artifact_name(
                    name=artifact_name,
                    actor=actor,
                )
            request = {**args, "actor": actor, "source_channel": channel, "delivery_binding": binding}
        except Exception as exc:
            if self.submit_workflow is not None:
                invalid = isinstance(exc, ValueError)
                message = "Invalid workflow selector." if invalid else "Workflow preparation failed before submission."
                return CapabilityResult(
                    status=RuntimeStatus.INVALID if invalid else RuntimeStatus.ERROR, text=message, llm_text=message,
                    structured={"kind": "rejected", "retry": "correct_input" if invalid else "do_not_retry"},
                    effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED),
                )
            if isinstance(exc, ValueError):
                return _invalid("Bunshin workflow request invalid", exc)
            return _error("Bunshin workflow start failed", exc)

        if self.submit_workflow is not None:
            return self.submit_workflow(request)
        try:
            payload = self._request_manager("start_workflow", request)
            self._wake()
            return _public_result("bunshin workflow created", payload)
        except ValueError as exc:
            return _invalid("Bunshin workflow request invalid", exc)
        except Exception as exc:
            return _error("Bunshin workflow start failed", exc)

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="bunshin",
        action_name="submit_artifact",
        guidance=ToolGuidance(
            search_objects=('artifact', 'artifacts'),
            search_terms=('publish', 'specification', 'design', 'architecture'),
            purpose="Publish a named durable Bunshin workflow artifact for later task calls.",
            use_when="When the user has a named architecture or design to reference in later workflow calls.",
            do_not_use_when="This does not execute the artifact. Not for unnamed or ad-hoc content.",
            failure_next_steps="Correct invalid input; the Manager owns content hash and internal identity.",
        ),
        InputModel=BunshinCapabilitiesBunshinPublicProviderSubmitArtifactInput,
        aliases=("submit_bunshin_artifact",),
        execution=INDIRECT_UNSAFE_LOCAL_WRITE,
    )
    def submit_artifact(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, channel = self._actor_and_channel(call)
            return self._write("submit_artifact", {
                **dict(call.args or {}),
                "actor": actor,
                "source_channel": channel,
                "trusted_internal_source": False,
            }, "bunshin artifact published")
        except ValueError as exc:
            return self._write_failure("Bunshin artifact invalid", exc)
        except Exception as exc:
            return self._write_failure("Bunshin artifact publish failed", exc)

    @capability_action(
        namespace=INTROSPECTION_NAMESPACE,
        scope="bunshin_task",
        action_name="search",
        guidance=ToolGuidance(
            search_objects=('task', 'tasks'),
            search_terms=('find', 'lookup',),
            purpose="Search the durable Bunshin Task Ledger for the current actor.",
            use_when='Before claiming a workflow cannot be found. Empty query lists most recently updated Tasks. An empty result means no matching actor-owned Task was found; broaden the query before declaring the workflow missing.',
            do_not_use_when="Not for live workflow state (use read_bunshin_task_status).",
            failure_next_steps="Correct invalid input; try a broader query if no results.",
        ),
        InputModel=BunshinCapabilitiesBunshinPublicProviderSearchInput,
        aliases=("search_bunshin_tasks",),
    )
    def search_tasks(self, call: IntrospectionCall) -> IntrospectionResult:
        try:
            actor, channel = self._actor_and_channel(call)
            args = dict(call.args or {})
            family = str(args.pop("family", "") or "").strip()
            payload = self.service.search_task_ledger(
                {
                    **args,
                    "family_id": family,
                    "actor": actor,
                    "source_channel": channel,
                }
            )
            public = _public_payload(payload)
            return IntrospectionResult(
                status=RuntimeStatus.OK,
                text="bunshin task search",
                structured=public,
                llm_text=render_titled_structured_for_llm("Bunshin task search", public),
            )
        except ValueError as exc:
            return IntrospectionResult(
                status=RuntimeStatus.INVALID,
                text="Bunshin task search invalid",
                structured=_exception_payload(exc),
                llm_text=render_diagnostic_record_for_llm(
                    "Bunshin task search invalid",
                    _exception_payload(exc),
                ),
            )
        except Exception as exc:
            return IntrospectionResult(
                status=RuntimeStatus.ERROR,
                text="Bunshin task search failed",
                structured=_exception_payload(exc),
                llm_text=render_diagnostic_record_for_llm(
                    "Bunshin task search failed",
                    _exception_payload(exc),
                ),
            )

    @capability_action(
        namespace=INTROSPECTION_NAMESPACE,
        scope="bunshin_task",
        action_name="status",
        guidance=ToolGuidance(
            search_objects=('task', 'tasks', 'workflow', 'workflows'),
            search_terms=('inspect', 'show', 'get', 'progress', 'phase', 'blocker', 'blockers', 'liveness', 'review', 'architecture'),
            search_intents=('read workflow liveness and blockers', 'read the pending human architecture review'),
            purpose="Read a named Bunshin Task and its current workflow progress, blockers, liveness and available next actions.",
            use_when=(
                "Checking workflow phase, module Coder/Verifier state, blockers, next legal actions, timings, or liveness. "
                "When workflow.human_review_available is true, call with view=human_review to read the durable review."
            ),
            do_not_use_when="Do not poll repeatedly after workflow acceptance; use read_bunshin_task_result when the conversation needs an internal result.",
            failure_next_steps="Correct the Task title; reconcile with search_bunshin_tasks if the title is uncertain.",
        ),
        InputModel=BunshinCapabilitiesBunshinPublicProviderStatusInput,
        aliases=("read_bunshin_task_status",),
    )
    def workflow_status(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, channel = self._actor_and_channel(call)
            task_id, workflow_id = self.service.resolve_task_workflow_selector(
                selector=str(call.args.get("task") or ""),
                actor=actor,
                include_terminal=True,
            )
            view = str(call.args.get("view") or "status")
            if view == "human_review" and not workflow_id:
                raise ValueError("Task has no workflow waiting for human review")
            payload = (
                self.manager_request(
                    "task_status",
                    {"task_id": task_id, "workflow_id": workflow_id, "view": view},
                )
                if self.manager_request is not None
                else self.service.task_status(
                    task_id,
                    workflow_id=workflow_id,
                    view=view,
                )
            )
            return _public_result("bunshin task status", payload)
        except ValueError as exc:
            return _invalid("bunshin task selection invalid", exc)
        except Exception as exc:
            return _error("Bunshin workflow status failed", exc)

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="bunshin", action_name="read_task_result",
        InputModel=BackgroundResultInput, aliases=("read_bunshin_task_result",),
        guidance=ToolGuidance(purpose="Read a completed background task's actual result; optionally wait briefly.",
            search_objects=("task", "tasks", "result", "results", "workflow", "workflows", "deliverable", "deliverables"),
            use_when="The current conversation needs the background task result.",
            do_not_use_when="Only inspecting progress; use read_bunshin_task_status instead.",
            failure_next_steps="Inspect the Task status and try again after it settles."),
        execution=INDIRECT_LOCAL_READ,
    )
    async def read_task_result(self, call: CapabilityCall) -> CapabilityResult:
        import asyncio
        import time
        from dataclasses import replace
        from pal.shared.tool_protocol import ToolContextMessageIR
        try:
            actor, _ = self._actor_and_channel(call)
            task_id, workflow_id = self.service.resolve_task_workflow_selector(
                selector=str(call.args["task"]), actor=actor, include_terminal=True)
            deadline = time.monotonic() + float(call.args.get("wait_seconds") or 0)
            while True:
                status = await asyncio.to_thread(self.service.task_status, task_id, workflow_id=workflow_id)
                workflow = dict(status.get("workflow") or {})
                if workflow.get("workflow_state") in {"COMPLETED", "REJECTED", "CANCELLED"}:
                    delivery = dict(workflow.get("delivery") or {})
                    result = _public_result("bunshin task result", {"workflow_id": workflow_id, "state": workflow["workflow_state"], "delivery": delivery})
                    if workflow.get("background_handoff"):
                        result = replace(result, context_messages=(ToolContextMessageIR(
                            content="Background task result has been explicitly read.",
                            semantic_kind="runtime_context",
                            metadata={"background_workflow_id": workflow_id},
                        ),))
                    return result
                if time.monotonic() >= deadline:
                    return _public_result("background task is not terminal", status)
                await asyncio.sleep(min(0.5, max(0, deadline - time.monotonic())))
        except Exception as exc:
            return _error("bunshin result read failed", exc)

    def resume_workflow(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, channel = self._actor_and_channel(call)
            _, workflow_id = self.service.resolve_task_workflow_selector(
                selector=str(call.args.get("task") or ""),
                actor=actor,
                include_terminal=False,
            )
            if not workflow_id:
                raise ValueError("Task has no active workflow to resume")
            return self._write("resume_workflow", dict(
                workflow_id=workflow_id,
                actor=actor,
                source_channel=channel,
            ), "bunshin workflow resume requested")
        except ValueError as exc:
            return self._write_failure("Bunshin workflow cannot resume", exc)
        except Exception as exc:
            return self._write_failure("Bunshin workflow resume failed", exc)

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="bunshin",
        action_name="restart_execution",
        guidance=ToolGuidance(
            search_terms=('rerun', 'retry', 'attempt', 'coder', 'coding', 'implementation', 'discard', 'baseline'),
            search_intents=('retry the implementation attempt from its accepted baseline',),
            search_objects=('execution', 'executions', 'attempt', 'attempts'),
            purpose="Discard the current execution attempt and restart from its accepted architecture or direct task baseline.",
            use_when="When execution policy or Coder behavior changed but the accepted architecture or direct task remains the intended baseline. Direct mode retains its pinned source snapshot and skips planning.",
            do_not_use_when="Not for architecture changes (start a new workflow). Not for transient failures (use resolve_bunshin_triage).",
            failure_next_steps="Correct invalid input; reconcile with read_bunshin_task_status before retrying.",
        ),
        InputModel=BunshinCapabilitiesBunshinPublicProviderRestartExecutionInput,
        aliases=("restart_bunshin_execution",),
        execution=INDIRECT_CONTROL,
    )
    def restart_execution(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, channel = self._actor_and_channel(call)
            _, workflow_id = self.service.resolve_task_workflow_selector(
                selector=str(call.args.get("task") or ""),
                actor=actor,
                include_terminal=False,
            )
            if not workflow_id:
                raise ValueError("Task has no active workflow to restart")
            return self._write("restart_execution", dict(
                workflow_id=workflow_id,
                actor=actor,
                source_channel=channel,
                reason=str(call.args.get("reason") or ""),
            ), "bunshin execution restart requested")
        except ValueError as exc:
            return self._write_failure("Bunshin execution restart invalid", exc)
        except Exception as exc:
            return self._write_failure("Bunshin execution restart failed", exc)

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="bunshin",
        action_name="resolve_triage",
        guidance=ToolGuidance(
            search_objects=('triage', 'item', 'items'),
            purpose="Mark one TRIAGE_REQUIRED workflow item as manually handled and resume it.",
            use_when="After the blocker has actually been addressed. Copy the exact semantic subject from workflow status (e.g. module:ohos_font).",
            do_not_use_when="Does not accept a candidate, waive verification, or skip a gate.",
            failure_next_steps="Correct invalid input; reconcile with read_bunshin_task_status before retrying.",
        ),
        InputModel=BunshinCapabilitiesBunshinPublicProviderResolveTriageInput,
        aliases=("resolve_bunshin_triage",),
        execution=INDIRECT_CONTROL,
    )
    def resolve_triage(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, channel = self._actor_and_channel(call)
            _, workflow_id = self.service.resolve_task_workflow_selector(
                selector=str(call.args.get("task") or ""),
                actor=actor,
                include_terminal=False,
            )
            if not workflow_id:
                raise ValueError("Task has no active workflow in triage")
            return self._write("resolve_triage", dict(
                workflow_id=workflow_id,
                actor=actor,
                source_channel=channel,
                subject=str(call.args.get("subject") or ""),
                resolution=str(call.args.get("resolution") or ""),
            ), "bunshin triage resolved")
        except ValueError as exc:
            return self._write_failure("Bunshin triage resolution invalid", exc)
        except Exception as exc:
            return self._write_failure("Bunshin triage resolution failed", exc)

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="bunshin",
        action_name="submit_human_decision",
        guidance=ToolGuidance(
            search_objects=('decision', 'decisions'),
            purpose="Submit Accept/Edit/Reject for an architecture review.",
            use_when="When an inline review card is unavailable and the user needs to decide manually.",
            do_not_use_when="Not for live workflow state queries (use read_bunshin_task_status).",
            failure_next_steps="Correct invalid input; the Manager validates actor, revision, and content atomically.",
        ),
        InputModel=BunshinCapabilitiesBunshinPublicProviderSubmitHumanDecisionInput,
        aliases=("submit_bunshin_human_decision",),
        execution=INDIRECT_CONTROL,
    )
    def submit_human_decision(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, channel = self._actor_and_channel(call)
            _, workflow_id = self.service.resolve_task_workflow_selector(
                selector=str(call.args.get("task") or ""),
                actor=actor,
                include_terminal=False,
            )
            if not workflow_id:
                raise ValueError("Task has no active workflow awaiting a decision")
            return self._write("submit_human_decision", {
                **{
                    key: value
                    for key, value in dict(call.args or {}).items()
                    if key != "task"
                },
                "workflow_id": workflow_id,
                "actor": actor,
                "source_channel": channel,
            }, "bunshin human decision accepted")
        except ValueError as exc:
            return self._write_failure("Bunshin human decision stale or invalid", exc)
        except Exception as exc:
            return self._write_failure("Bunshin human decision failed", exc)

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="bunshin",
        action_name="rebind_task_delivery",
        InputModel=BunshinCapabilitiesBunshinPublicProviderRebindTaskDeliveryInput,
        aliases=("rebind_bunshin_task_delivery",),
        guidance=ToolGuidance(
            search_terms=('delivery', 'destination', 'output', 'reply', 'channel', 'recipient', 'routing'),
            search_intents=('change the reply destination for this task',),
            search_objects=('delivery', 'deliveries', 'target', 'targets'),
            purpose="Rebind one Task's Manager-owned reply target without changing its workflow.",
            use_when="Use only after the user explicitly names a Task and destination channel endpoint.",
            do_not_use_when="Do not use merely because the user contacted Pal from another channel; ordinary conversation never moves Task delivery.",
            failure_next_steps="Use list_channel_endpoints to find endpoint names or correct the exact Task title; never edit workflow state to repair delivery.",
        ),
        execution=INDIRECT_CONTROL,
    )
    def rebind_task_delivery(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, _channel = self._actor_and_channel(call)
            task_id = self.service.resolve_task_selector(
                selector=str(call.args.get("task") or ""),
                actor=actor,
            )
            binding = self._resolve_rebind_binding(
                call,
                str(call.args.get("channel_name") or ""),
            )
            request = {"task_id": task_id, "binding": binding}
            if self.submit_operation is not None:
                return self.submit_operation(
                    "rebind_task_delivery", {**request, "task": str(call.args.get("task") or "").strip()},
                    "bunshin Task delivery rebound",
                )
            payload = self._request_manager("rebind_task_delivery", request)
            public = {
                "task": str(call.args.get("task") or "").strip(),
                "channel_name": str(binding.get("channel_id") or "").strip(),
                "channel_id": str(binding.get("channel_id") or "").strip(),
                "changed": bool(payload.get("changed")),
            }
            return _public_result("bunshin Task delivery rebound", public)
        except ValueError as exc:
            return self._write_failure("bunshin Task delivery rebind invalid", exc)
        except Exception as exc:
            return self._write_failure("bunshin Task delivery rebind failed", exc)

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="bunshin",
        action_name="answer_question",
        guidance=ToolGuidance(
            search_objects=('question', 'questions'),
            search_terms=('respond', 'clarification',),
            purpose="Answer the single pending Architect question for the named Task.",
            use_when="When the user's response is not one of the inline options.",
            do_not_use_when="Not for multiple-choice answers (use inline options when available).",
            failure_next_steps="Correct invalid input; the Architect receives the answer through its existing tool call.",
        ),
        InputModel=BunshinCapabilitiesBunshinPublicProviderAnswerQuestionInput,
        aliases=("answer_bunshin_question",),
        execution=INDIRECT_CONTROL,
    )
    def answer_question(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, channel = self._actor_and_channel(call)
            _, workflow_id = self.service.resolve_task_workflow_selector(
                selector=str(call.args.get("task") or ""),
                actor=actor,
                include_terminal=False,
            )
            if not workflow_id:
                raise ValueError("Task has no active workflow question")
            if self.manager_request is None:
                raise RuntimeError("bunshin sidecar request path is unavailable")
            request = {
                "workflow_id": workflow_id,
                "answer": str(call.args.get("answer") or ""),
            }
            if self.submit_operation is not None:
                return self.submit_operation("answer_workflow_question", request, "bunshin question answered")
            payload = self._request_manager("answer_workflow_question", request)
            return _public_result("bunshin question answered", payload)
        except ValueError as exc:
            return self._write_failure("bunshin question answer invalid", exc)
        except Exception as exc:
            return self._write_failure("bunshin question answer failed", exc)

    @capability_action(
        namespace=OPERATION_NAMESPACE,
        scope="bunshin",
        action_name="control_workflow",
        guidance=ToolGuidance(
            search_enum_fields=("operation",),
            search_terms=('stop', 'task', 'async', 'pause', 'resume', 'cancel', 'archive', 'recover'),
            search_objects=('workflow', 'workflows'),
            purpose="Pause, resume, cancel or archive the named Task's current Bunshin workflow.",
            use_when="Pause/cancel request an asynchronous stop. Resume continues a deliberately paused workflow or moves orphaned worker-owned work into TRIAGE_REQUIRED; it does not resolve blockers. Archive hides only a completed/rejected/cancelled workflow from default search while keeping its reusable Task active; include_archived=true finds its history.",
            do_not_use_when="Starting a workflow (use start_bunshin_workflow), discarding an execution attempt (use restart_bunshin_execution), or resolving a specific blocker (use resolve_bunshin_triage). Read progress with read_bunshin_task_status.",
            failure_next_steps="Verify the Task title with search_bunshin_tasks and current state with read_bunshin_task_status before retrying. Active workflows must finish cancellation before archive; repeated archive reports no change.",
        ),
        InputModel=BunshinCapabilitiesBunshinPublicProviderControlWorkflowInput,
        aliases=("control_bunshin_workflow",),
        execution=INDIRECT_CONTROL,
    )
    def control_workflow(self, call: CapabilityCall) -> CapabilityResult:
        operation = call.args.get("operation")
        if operation == "resume":
            return self.resume_workflow(call)
        if operation == "archive":
            return self.archive_workflow(call)
        if operation not in ("pause", "cancel"):
            return _invalid("Bunshin workflow control invalid", ValueError(
                "operation must be pause, resume, cancel or archive"))
        return self._pause_or_cancel_workflow(call)

    def _pause_or_cancel_workflow(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, channel = self._actor_and_channel(call)
            operation = str(call.args.get("operation") or "")
            _, workflow_id = self.service.resolve_task_workflow_selector(
                selector=str(call.args.get("task") or ""),
                actor=actor,
                include_terminal=False,
                include_restarting=operation == "cancel",
            )
            if not workflow_id:
                raise ValueError("Task has no active workflow to control")
            return self._write("control_workflow", dict(
                workflow_id=workflow_id,
                command=operation,
                actor=actor,
                source_channel=channel,
                reason=str(call.args.get("reason") or ""),
            ), "bunshin workflow control requested")
        except ValueError as exc:
            return self._write_failure("Bunshin workflow control invalid", exc)
        except Exception as exc:
            return self._write_failure("Bunshin workflow control failed", exc)

    def archive_workflow(self, call: CapabilityCall) -> CapabilityResult:
        try:
            actor, channel = self._actor_and_channel(call)
            _, workflow_id = self.service.resolve_task_workflow_selector(
                selector=str(call.args.get("task") or ""),
                actor=actor,
                include_terminal=True,
            )
            if not workflow_id:
                raise ValueError("Task has no workflow to archive")
            return self._write("archive_workflow", dict(
                workflow_id=workflow_id,
                actor=actor,
                reason=str(call.args.get("reason") or ""),
            ), "bunshin workflow archived")
        except ValueError as exc:
            return self._write_failure("Bunshin workflow archive invalid", exc)
        except Exception as exc:
            return self._write_failure("Bunshin workflow archive failed", exc)

    def _actor_and_channel(self, call: CapabilityCall) -> tuple[str, str]:
        actor = str(call.meta.get("actor_id") or call.meta.get("persona_id") or "pal")
        binding = self._capture_delivery_binding(call)
        return actor, str(binding.get("channel_id") or "local")

    def _capture_delivery_binding(self, call: CapabilityCall) -> dict[str, Any]:
        turn_id = str(call.meta.get("turn_id") or "")
        if self.capture_delivery is not None:
            return self.capture_delivery(turn_id)
        if self.context is None or not turn_id:
            return {}
        port = self.context.execution_runtime.turn_io
        if port is None:
            return {}
        return dict(port.capture_delivery_binding(turn_id))

    def _resolve_rebind_binding(
        self,
        call: CapabilityCall,
        channel_id: str,
    ) -> dict[str, Any]:
        requested = str(channel_id or "").strip()
        if not requested:
            raise ValueError("channel_id is required")
        current = self._capture_delivery_binding(call)
        if requested == str(current.get("channel_id") or ""):
            return current
        if self.capture_destination is not None:
            return self.capture_destination(str(call.meta.get("turn_id") or ""), requested)
        if self.context is None:
            raise ValueError("channel runtime is unavailable")
        runtime = self.context.port_registry.get("channel:channel")
        endpoint = runtime.get_endpoint(requested) if runtime is not None else None
        if endpoint is None:
            raise ValueError(f"channel endpoint {requested!r} was not found")
        if not bool(getattr(endpoint, "attached", False)):
            raise ValueError(f"channel endpoint {requested!r} is detached")
        if not bool(getattr(endpoint, "enabled", False)):
            raise ValueError(f"channel endpoint {requested!r} is disabled")
        reply_target = dict(endpoint.derive_default_reply_target() or {})
        if not reply_target:
            raise ValueError(
                f"channel endpoint {requested!r} has no unambiguous reply target"
            )
        channel_kind = str(endpoint.endpoint.channel_kind or "")
        return {
            "channel_id": requested,
            "channel_kind": channel_kind,
            "reply_target": reply_target,
            "control_scope_key": str(
                reply_target.get("control_scope_key")
                or f"{channel_kind}:{requested}"
            ),
        }

    def _wake(self) -> None:
        if self.wake_manager is None:
            raise RuntimeError("bunshin sidecar lifecycle is not configured")
        self.wake_manager()

    def _request_manager(self, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        if self.manager_request is None:
            raise RuntimeError("bunshin sidecar request transport is not configured")
        return self.manager_request(method, dict(params or {}))


def _dedupe_strings(value: Any) -> list[str]:
    result: list[str] = []
    seen: set[str] = set()
    for item in list(value or []):
        text = str(item or "").strip()
        if text and text not in seen:
            seen.add(text)
            result.append(text)
    return result


def _public_result(title: str, payload: dict[str, Any]) -> CapabilityResult:
    public = _public_payload(payload)
    return CapabilityResult(
        status=RuntimeStatus.OK,
        text=title,
        structured=public,
        llm_text=render_diagnostic_record_for_llm(title, public),
    )


def _public_payload(value: Any) -> Any:
    if isinstance(value, list):
        return [_public_payload(item) for item in value]
    if not isinstance(value, dict):
        return value
    hidden = {
        "workflow_id",
        "task_id",
        "revision_id",
        "architecture_revision_id",
        "aggregate_id",
        "active_aggregate_id",
        "active_aggregate_type",
        "active_worker",
        "workflow_name",
        "decision_token",
        "actor_id",
        "active_channel_id",
        "route",
        "control_route",
        "request_ref",
        "artifact_ref",
        "last_progress_event_id",
    }
    aliases = {
        "task_name": "task",
        "current_phase": "phase",
        "workflow_state": "state",
        "active_node_state": "active_state",
    }
    result: dict[str, Any] = {}
    for raw_key, item in value.items():
        key = str(raw_key)
        lowered = key.casefold()
        if key in hidden or key.endswith("_ref") or key.endswith("_sha") or "sha256" in lowered:
            continue
        if key == "next_action" and item == "manager_outbox_tick":
            result["next_action"] = "background orchestration"
            continue
        public_key = aliases.get(key, key)
        public_value = _public_payload(item)
        if public_key == "last_progress_event" and isinstance(public_value, dict):
            public_value.pop("aggregate_type", None)
        result[public_key] = public_value
    return result


def _exception_payload(exc: Exception) -> dict[str, Any]:
    payload: dict[str, Any] = {"error": exception_reason(exc), "error_type": type(exc).__name__}
    if isinstance(exc, SidecarRpcError):
        payload["rpc_kind"] = exc.kind
        payload["rpc_details"] = exc.payload
    return payload


def _invalid(title: str, exc: Exception) -> CapabilityResult:
    payload = _exception_payload(exc)
    return CapabilityResult(
        status=RuntimeStatus.INVALID,
        text=title,
        structured=payload,
        llm_text=f"{title}: {payload['error']}",
    )


def _error(title: str, exc: Exception) -> CapabilityResult:
    payload = _exception_payload(exc)
    return CapabilityResult(
        status=RuntimeStatus.ERROR,
        text=title,
        structured=payload,
        llm_text=f"{title}: {payload['error']}",
    )
