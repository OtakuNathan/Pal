from __future__ import annotations

from pal.bunshin.event_contracts import channel_result_requested
from pal.bunshin.scheduled_inputs import archive_identity
from pal.bunshin.workspace_identity import managed_workspace, portable_workspace, resolve_workspace
from pal.bunshin.workflow_request_values import _normalize_workspace as _normalize_workspace
from pal.bunshin.workflow_request_values import _normalize_references as _normalize_references
from pal.bunshin.workflow_request_values import _normalize_skill_refs as _normalize_skill_refs
from pal.bunshin.workflow_request_values import _file_uri_path as _file_uri_path

import hashlib
import json
from dataclasses import dataclass, field
from datetime import UTC, datetime
from pathlib import Path
from typing import Any, Iterable, Mapping, Sequence
from uuid import uuid4

from pal.bunshin.contract_runtime import ContractArtifactAccess, ResearchMode
from pal.bunshin.adapters import SOFTWARE_GIT_ADAPTER
from pal.bunshin.artifacts import ArtifactRef, ContentAddressedArtifactStore
from pal.bunshin.architecture_compilation import (
    compiled_architecture_definition_from_mapping,
)
from pal.bunshin.workflow_catalog import BunshinWorkflowCatalog
from pal.bunshin.contract_protocol import (
    CONTRACT_ARTIFACT,
    compile_contract_markdown,
    software_contract_projection,
    validate_contract_payload,
)
from pal.bunshin.contracts import ActionEnvelope, AggregateSnapshot, AggregateType, DispatchResult, SubmissionInvariantError, WorkflowRequestRejected
from pal.bunshin.machines import LIVENESS_REQUIRED_STATES
from pal.bunshin.human_review import task_revision_review_markdown
from pal.bunshin.input_binding import (
    INPUT_BINDING_MANIFEST_ARTIFACT,
    INPUT_BINDING_SCHEMA_VERSION,
    BoundInputError,
    InputBindingManifest,
    capture_input_binding,
    declared_inputs_from_references,
)
from pal.bunshin.workflow_status import WorkflowStatusReader, _public_triage_candidate, _triage_subject
from pal.bunshin.repository import BunshinRepository
from pal.bunshin.checkpoint import RoleCheckpointOpener, PortableRoleCheckpointOpener
from pal.bunshin.cycle_protocol import CycleAction
from pal.bunshin.workflow_runtime import WorkflowCoordinator
from pal.bunshin.paths import inferred_project_name
from pal.bunshin.replan import compile_architecture_finding_markdown
from pal.bunshin.role_contracts import (
    family_execution_adapter,
    role_endpoint_bindings,
    validate_family_binding_payload,
)
from pal.bunshin.skeleton import (
    GitBackedSkeletonService,
    compile_skeleton_markdown,
    review_architecture_skeleton,
)
from pal.bunshin.task_ledger import (
    TASK_LEDGER_ARTIFACT,
    TaskLedgerService,
    TaskRevisionAuthority,
    snapshot_task_spec_file,
    validate_task_ledger,
)


ROUTER_OPERATIONS = {
    "new_requirement",
    "execute_trusted",
    "review_then_execute",
    "standalone_review",
    "review_and_repair",
}

@dataclass
class BunshinWorkflowService:
    runtime_root: Path
    checkpoint_opener: RoleCheckpointOpener = field(default_factory=PortableRoleCheckpointOpener)
    repository: BunshinRepository = field(init=False)
    artifacts: ContentAddressedArtifactStore = field(init=False)
    contracts: ContractArtifactAccess = field(init=False)
    catalog: BunshinWorkflowCatalog = field(init=False)
    skeleton: GitBackedSkeletonService = field(init=False)
    task_ledger: TaskLedgerService = field(init=False)

    status_reader: WorkflowStatusReader = field(init=False)

    def __post_init__(self) -> None:
        self.repository = BunshinRepository(Path(self.runtime_root), checkpoint_opener=self.checkpoint_opener)
        self.artifacts = ContentAddressedArtifactStore(Path(self.runtime_root), self.repository.artifacts)
        self.contracts = ContractArtifactAccess(self.artifacts, self.repository)
        self.catalog = BunshinWorkflowCatalog(Path(self.runtime_root), self.artifacts)
        self.skeleton = GitBackedSkeletonService(Path(self.runtime_root), self.artifacts)
        self.status_reader = WorkflowStatusReader(
            self.repository, self.artifacts, self._triage_candidates, self.render_human_review_markdown,
        )
        self.task_ledger = TaskLedgerService(Path(self.runtime_root), self.artifacts)

    def create_task(self, request: Mapping[str, Any]) -> dict[str, Any]:
        create_action = self._prepare_task_creation(request)
        delivery_binding = request.get("delivery_binding")
        result = (
            self.repository.transitions.dispatch_task_with_delivery(
                create_action,
                binding=dict(delivery_binding),
            )
            if isinstance(delivery_binding, Mapping) and delivery_binding
            else self.repository.transitions.dispatch(create_action)
        )
        return {
            "status": "created",
            "task_id": create_action.aggregate_id,
            "state": result.snapshot.state,
            "profile": create_action.payload["primary_profile_id"],
            "family": create_action.payload["family_id"],
            "family_binding_ref": create_action.payload["family_binding_ref"],
            "task_revision_ref": create_action.payload["task_revision_ref"],
        }

    def _prepare_task_creation(self, data: Mapping[str, Any]) -> ActionEnvelope:
        task_id = str(data.get("task_id") or f"task_{uuid4().hex}").strip()
        title = str(data.get("title") or "").strip()
        objective = str(data.get("objective") or data.get("goal") or "").strip()
        if title == "__PROACTIVE__" and task_id != "__PROACTIVE__":
            raise ValueError("__PROACTIVE__ is a reserved system Task")
        primary_profile = self.catalog.profile(str(data.get("profile") or "").strip())
        primary_profile_id = primary_profile.canonical_profile_id
        family_id = primary_profile.profile_group.replace("/", ".")
        workspace = managed_workspace(self.runtime_root, _normalize_workspace(data.get("workspace")), title, family_id)
        if not title or not objective or not workspace:
            raise ValueError("task requires title, objective, profile, and workspace")
        family_binding_ref = self.catalog.publish_family_binding(primary_profile_id)
        revision_ref = self._publish_task_revision(
            task_id=task_id,
            revision=1,
            title=title,
            objective=objective,
            primary_profile_id=primary_profile_id,
            family_id=family_id,
            family_binding_ref=family_binding_ref.to_dict(),
            workspace=workspace,
            references=_normalize_references(data.get("references")),
            policies=dict(data.get("policies") or {}),
            actor=str(data.get("actor") or "pal"),
        )
        return ActionEnvelope(
            action_type="CREATE_TASK",
            workflow_id="",
            aggregate_type=AggregateType.TASK,
            aggregate_id=task_id,
            actor=str(data.get("actor") or "pal"),
            source_channel=str(data.get("source_channel") or "local"),
            expected_version=0,
            idempotency_key=f"create-task:{task_id}",
            payload={
                "title": title,
                "objective": objective,
                "primary_profile_id": primary_profile_id,
                "family_id": family_id,
                "family_binding_ref": family_binding_ref.to_dict(),
                "workspace_key": _workspace_key(workspace),
                **({"managed_git": True} if workspace.get("managed_git") else {}),
                "task_revision": 1,
                "task_revision_ref": revision_ref.to_dict(),
                "owner": str(data.get("actor") or "pal"),
            },
        )

    def prepare_requirements(self, request: Mapping[str, Any]) -> dict[str, Any]:
        """Publish the immutable initial task specification used by every V2 role."""

        data = dict(request)
        forbidden = {
            "requirements",
            "sections",
            "strengths",
            "source_coverage",
            "source_documents",
            "source_artifact_refs",
        }.intersection(data)
        if forbidden:
            raise ValueError(
                "V2 no longer accepts normalized Requirements fields: "
                + ", ".join(sorted(forbidden))
            )
        task_spec = data.get("task_spec")
        if not isinstance(task_spec, Mapping) or not task_spec:
            raise ValueError("prepare_requirements requires a non-empty task_spec object")
        ref = self.task_ledger.publish(
            title=str(data.get("title") or "Task"),
            task_spec=dict(task_spec),
            actor=str(data.get("actor") or "pal"),
            source_channel=str(data.get("source_channel") or "local"),
        )
        return {"status": "prepared", "requirements_ref": ref.to_dict()}

    def search_tasks(self, request: Mapping[str, Any]) -> dict[str, Any]:
        data = dict(request)
        tasks = self.repository.search.search_tasks(
            query=str(data.get("query") or ""),
            task_id=str(data.get("task_id") or ""),
            family_id=str(data.get("family_id") or ""),
            owner=str(data.get("owner") or ""),
            include_archived=bool(data.get("include_archived")),
            limit=int(data.get("limit") or 20),
        )
        return {"status": "ok", "tasks": list(tasks), "count": len(tasks)}

    def search_task_ledger(self, request: Mapping[str, Any]) -> dict[str, Any]:
        data = dict(request)
        actor = str(data.get("actor") or "pal")
        tasks = self.repository.search.search_tasks(
            query=str(data.get("query") or ""),
            family_id=str(data.get("family_id") or ""),
            owner=actor,
            include_archived=bool(data.get("include_archived")),
            limit=int(data.get("limit") or 10),
        )
        items: list[dict[str, Any]] = []
        for task in tasks:
            workflows = self.repository.search.search_workflows(
                actor_id=actor,
                task_id=str(task["task_id"]),
                include_terminal=True,
                include_archived=bool(data.get("include_archived")),
                limit=20,
            )
            workflow_items: list[dict[str, Any]] = []
            for workflow in workflows:
                projection = self.repository.queries.read_workflow_projection(str(workflow["workflow_id"])) or {}
                workflow_items.append(
                    {
                        "name": str(workflow.get("workflow_name") or workflow.get("task_title") or ""),
                        "state": str(workflow.get("workflow_state") or ""),
                        "archived": bool(workflow.get("archived")),
                        "phase": str(projection.get("current_phase") or ""),
                        "liveness": str(projection.get("liveness") or ""),
                        "waiting_for_user": bool(projection.get("waiting_for_user")),
                        "updated_at": str(workflow.get("updated_at") or ""),
                    }
                )
            items.append(
                {
                    "task_id": str(task["task_id"]),
                    "title": str(task.get("title") or ""),
                    "objective": str(task.get("objective") or ""),
                    "profile": str(task.get("profile_id") or ""),
                    "family": str(task.get("family_id") or ""),
                    "workspace": str(task.get("workspace_key") or ""),
                    "state": str(task.get("state") or ""),
                    "score": float(task.get("score") or 0.0),
                    "updated_at": str(task.get("updated_at") or ""),
                    "workflows": workflow_items,
                }
            )
        return {"status": "ok", "query": str(data.get("query") or ""), "tasks": items, "count": len(items)}

    def update_task(self, request: Mapping[str, Any]) -> dict[str, Any]:
        data = dict(request)
        task_id = str(data.get("task_id") or "").strip()
        task = self.repository.snapshots.read_snapshot(AggregateType.TASK, task_id)
        if task is None or task.state != "ACTIVE":
            raise ValueError(f"active task not found: {task_id}")
        if data.get("profile") and str(data["profile"]) != str(task.payload.get("primary_profile_id") or ""):
            raise ValueError("task profile is immutable")
        previous_ref = dict(task.payload.get("task_revision_ref") or {})
        previous = dict(self.artifacts.read_json(previous_ref))
        title = str(data.get("title") or previous.get("title") or "").strip()
        objective = str(data.get("objective") or previous.get("objective") or "").strip()
        workspace = _normalize_workspace(data.get("workspace") or previous.get("workspace"))
        if data.get("workspace") and (dict(previous.get("workspace") or {}).get("managed_git") or workspace.get("kind") == "managed_git" or workspace.get("managed_git")):
            raise ValueError("managed workspace identity is immutable; create or select its Task")
        references = (
            _normalize_references(data["references"])
            if "references" in data
            else _normalize_references(previous.get("references"))
        )
        policies = dict(data["policies"]) if "policies" in data else dict(previous.get("policies") or {})
        revision = int(previous.get("revision") or task.payload.get("task_revision") or 1) + 1
        revision_ref = self._publish_task_revision(
            task_id=task_id,
            revision=revision,
            title=title,
            objective=objective,
            primary_profile_id=str(task.payload.get("primary_profile_id") or ""),
            family_id=str(task.payload.get("family_id") or ""),
            family_binding_ref=dict(task.payload.get("family_binding_ref") or {}),
            workspace=workspace,
            references=references,
            policies=policies,
            actor=str(data.get("actor") or "pal"),
            parent_ref=previous_ref,
        )
        result = self.repository.transitions.dispatch(
            ActionEnvelope(
                action_type="UPDATE_TASK_CONTEXT",
                workflow_id="",
                aggregate_type=AggregateType.TASK,
                aggregate_id=task_id,
                actor=str(data.get("actor") or "pal"),
                source_channel=str(data.get("source_channel") or "local"),
                expected_version=task.version,
                idempotency_key=f"update-task:{task_id}:{revision_ref.sha256}",
                payload={
                    "title": title,
                    "objective": objective,
                    "workspace_key": _workspace_key(workspace),
                    "task_revision": revision,
                    "task_revision_ref": revision_ref.to_dict(),
                },
            )
        )
        return {"status": "updated", "task_id": task_id, "state": result.snapshot.state, "task_revision_ref": revision_ref.to_dict()}

    def archive_task(self, request: Mapping[str, Any]) -> dict[str, Any]:
        data = dict(request)
        task_id = str(data.get("task_id") or "").strip()
        with self.repository.transaction() as unit:
            task = unit.snapshots.read_snapshot(AggregateType.TASK, task_id)
            if task is None or task.state != "ACTIVE":
                raise ValueError(f"active task not found: {task_id}")
            if unit.queries.has_nonterminal_workflows_for_task(task_id):
                raise ValueError("task has nonterminal workflows")
            result = unit.transitions.dispatch(
                ActionEnvelope(
                    action_type="ARCHIVE_TASK",
                    workflow_id="",
                    aggregate_type=AggregateType.TASK,
                    aggregate_id=task_id,
                    actor=str(data.get("actor") or "pal"),
                    source_channel=str(data.get("source_channel") or "local"),
                    expected_version=task.version,
                    idempotency_key=f"archive-task:{task_id}",
                    payload={"archive_reason": str(data.get("reason") or "")},
                )
            )
        return {"status": "archived", "task_id": task_id, "state": result.snapshot.state}

    def start_scheduled_run(self, data: Mapping[str, Any]) -> dict[str, Any]:
        from pal.bunshin.scheduled_workflows import start_scheduled_run
        return start_scheduled_run(self, data)

    def start_workflow(self, request: Mapping[str, Any], *, replacing_workflow_id: str = "") -> dict[str, Any]:
        data = dict(request)
        _validate_start_workflow_shape(data)
        actor = str(data.get("actor") or "pal").strip()
        recovered_workflow_id = ""
        if data.get("restart_cancelled_plan"):
            recovered_workflow_id, recovered_inputs = self._cancelled_plan_start_inputs(data, actor=actor)
            data.update(recovered_inputs)
        source_channel = str(data.get("source_channel") or "local").strip()
        delivery_binding = dict(data.get("delivery_binding") or {})
        operation = str(data.get("operation") or "new_requirement").strip().lower()
        if operation not in ROUTER_OPERATIONS:
            raise WorkflowRequestRejected("operation is not a supported workflow operation")
        execution_mode = str(data.get("execution_mode") or "planned")
        if execution_mode not in {"planned", "direct"}:
            raise WorkflowRequestRejected("execution_mode must be planned or direct")
        if execution_mode == "direct" and operation != "new_requirement":
            raise WorkflowRequestRejected("execution_mode=direct requires operation=new_requirement")
        raw_goal = str(data.get("goal") or "")
        goal = raw_goal.strip()
        artifact_ref = _artifact_ref_mapping(data.get("artifact_ref"))
        requirements_ref = _artifact_ref_mapping(data.get("requirements_ref"))
        if operation == "new_requirement" and not goal:
            raise WorkflowRequestRejected("goal is required for operation=new_requirement")
        if operation != "new_requirement" and not artifact_ref:
            raise WorkflowRequestRejected(
                "The selected operation requires artifact_ref. In start_bunshin_workflow, "
                "pass the submitted artifact name in the artifact field."
            )
        if data.get("task_spec_file") is not None:
            if operation != "new_requirement" or requirements_ref:
                raise WorkflowRequestRejected("task_spec_file requires new_requirement without an existing task ledger")
            data["task_spec"] = snapshot_task_spec_file(data.pop("task_spec_file"), data.get("task_spec"))

        task_id = str(data.get("task_id") or "").strip()
        task_was_selected = bool(task_id)
        if task_id == "__PROACTIVE__" and not data.get("scheduled_run_id") and not replacing_workflow_id:
            raise WorkflowRequestRejected("scheduled Task execution is owned by Proactive")
        create_task = None
        if not task_id:
            if not delivery_binding:
                raise WorkflowRequestRejected(
                    "one-click start_workflow requires delivery_binding"
                )
            task_id, create_task = self._prepare_task_for_workflow(data)
        if create_task is None:
            task = self.repository.snapshots.read_snapshot(AggregateType.TASK, task_id)
            if task is None or task.state != "ACTIVE":
                raise WorkflowRequestRejected("start_workflow requires an active task_id")
            task_payload = task.payload
        else:
            task_payload = create_task.payload
        workflow_id = str(data.get("workflow_id") or f"wf_{uuid4().hex}").strip()
        if task_was_selected and data.get("workspace"):
            raise WorkflowRequestRejected("workspace is owned by the selected Task; omit workspace or update the Task")
        if task_was_selected and data.get("profile"):
            raise WorkflowRequestRejected("profile is owned by the selected Task; omit profile or create a new Task")
        frozen_execution_source = None
        if replacing_workflow_id:
            frozen_execution_source = self._workflow_snapshot(replacing_workflow_id)
            if frozen_execution_source.payload.get("task_id") != task_id:
                raise WorkflowRequestRejected("execution restart belongs to another Task")
            if data.get("role_endpoints"):
                raise WorkflowRequestRejected("execution restart reuses the original workflow role endpoints")
            for field in ("scheduled_run_id", "scheduled_task_name", "scheduled_request_fingerprint",
                          "frozen_delivery_binding", "channel_delivery_requested", "discard_output"):
                if field in frozen_execution_source.payload:
                    data[field] = frozen_execution_source.payload[field]
            if data.get("frozen_delivery_binding"):
                delivery_binding = dict(data["frozen_delivery_binding"])
            data["memory_policy"] = frozen_execution_source.payload.get("memory_policy") or "enabled"
        task_revision_ref = dict((frozen_execution_source.payload if frozen_execution_source else task_payload).get("task_revision_ref") or {})

        task_revision = dict(self.artifacts.read_json(task_revision_ref))
        memory_policy = str(data.get("memory_policy") or dict(task_revision.get("policies") or {}).get("memory_policy") or "enabled")
        if memory_policy not in {"enabled", "disabled"}:
            raise WorkflowRequestRejected("memory_policy must be enabled or disabled")
        workflow_name = str(
            task_revision.get("title") or goal or "Bunshin workflow"
        ).strip()
        workspace = resolve_workspace(self.runtime_root, _normalize_workspace(task_revision.get("workspace")))
        family_binding_ref = _artifact_ref_mapping((frozen_execution_source.payload if frozen_execution_source else task_payload).get("family_binding_ref"))
        if not family_binding_ref:
            raise WorkflowRequestRejected("Task has no pinned FamilyBindingArtifact")
        primary_profile_id = str(task_payload.get("primary_profile_id") or "").strip()
        if frozen_execution_source is None and operation == "new_requirement" and not artifact_ref and primary_profile_id:
            try:
                family_binding_ref = self.catalog.publish_family_binding(
                    primary_profile_id
                ).to_dict()
            except ValueError:
                pass
        validate_family_binding_payload(
            dict(self.artifacts.read_json(family_binding_ref))
        )
        if execution_mode == "direct" and frozen_execution_source is None:
            family_binding_ref = self.catalog.bind_direct(
                family_binding_ref, dict(data.get("role_overrides") or {}),
            ).to_dict()
        elif data.get("role_overrides") and frozen_execution_source is None:
            family_binding_ref = self.catalog.bind_planned(family_binding_ref, dict(data["role_overrides"]), operation=operation).to_dict()
        if data.get("role_endpoints") and frozen_execution_source is None:
            family_binding_ref = self.catalog.bind_role_endpoints(
                family_binding_ref, dict(data["role_endpoints"]),
            ).to_dict()
        effective_binding = self.artifacts.read_json(family_binding_ref)
        if workspace.get("managed_git") and execution_mode != "direct":
            raise WorkflowRequestRejected("managed Git tasks require direct execution; planned artifact tasks retain their existing workspace adapter")
        delivery_policy = ("files" if execution_mode == "direct" and effective_binding.get("family_id") == "general"
                           else "git" if effective_binding.get("execution_adapter") == "software_git.v2" else "artifact")
        if frozen_execution_source is not None:
            channel_delivery_requested = channel_result_requested(frozen_execution_source.payload)
        elif data.get("scheduled_run_id"):
            channel_delivery_requested = bool(data.get("channel_delivery_requested"))
        else:
            recipient = data.get("result_recipient")
            if recipient not in (None, "resident", "channel"):
                raise WorkflowRequestRejected("result_recipient must be resident or channel")
            if recipient == "resident" and delivery_policy != "files":
                raise WorkflowRequestRejected("resident-only result delivery requires General Direct")
            channel_delivery_requested = recipient == "channel" if recipient is not None else delivery_policy != "files"
        research_mode = ResearchMode(str(data.get("research_mode") or ResearchMode.LOCAL_ONLY))
        task_spec = data.get("task_spec")
        if task_spec is not None and (not isinstance(task_spec, Mapping) or not task_spec):
            raise WorkflowRequestRejected("task_spec must be a non-empty object")
        if operation != "new_requirement" and task_spec is not None:
            raise WorkflowRequestRejected("task_spec is only valid for operation=new_requirement")
        if requirements_ref and task_spec is not None:
            raise WorkflowRequestRejected("task_spec cannot be combined with an existing task ledger")
        if operation == "new_requirement" and not requirements_ref:
            if not isinstance(task_spec, Mapping) or not task_spec:
                raise WorkflowRequestRejected("operation=new_requirement requires task_spec or task_spec_file without an existing task ledger")
            requirements_ref = self.task_ledger.publish(
                title=str(data.get("title") or goal or "Task"),
                task_spec=dict(task_spec),
                actor=actor,
                source_channel=source_channel,
            ).to_dict()
        if operation in {"execute_trusted", "review_then_execute"}:
            self._validate_external_architecture_ref(
                artifact_ref,
                trusted_required=operation == "execute_trusted",
                family_binding_ref=family_binding_ref,
            )
            architecture = dict(self.artifacts.read_json(artifact_ref))
            architecture_requirements_ref = dict(
                architecture.get("requirements_ref") or {}
            )
            if requirements_ref and requirements_ref != architecture_requirements_ref:
                raise ValueError(
                    "workflow task ledger differs from the imported architecture"
                )
            requirements_ref = architecture_requirements_ref
        if requirements_ref:
            record = self.repository.artifacts.read_artifact_record(str(requirements_ref.get("sha256") or ""))
            if record is None or str(record.get("artifact_type") or "") != TASK_LEDGER_ARTIFACT:
                raise ValueError(
                    "task truth must reference a durable TaskLedgerArtifact"
                )
        if operation == "review_and_repair" and str(task_payload.get("family_id") or "") == "software_engineering":
            self._validate_external_architecture_ref(
                artifact_ref,
                trusted_required=False,
                family_binding_ref=family_binding_ref,
            )
            repair_artifact = dict(self.artifacts.read_json(artifact_ref))
            repair_modules = dict(
                dict(repair_artifact.get("contract") or {}).get("modules")
                or {}
            )
            repair_implementation_modules = {
                name: module
                for name, module in repair_modules.items()
                if str(dict(module or {}).get("execution") or "") == "produce"
            }
            if len(repair_implementation_modules) != 1:
                raise ValueError(
                    "software review_and_repair requires a bounded "
                    "single-module ContractArtifact"
                )
        if execution_mode == "direct":
            from pal.bunshin.direct_contract import deliverable_paths
            deliverable_paths(self.artifacts.read_json(requirements_ref)["original"])
        skill_refs = _normalize_skill_refs(data.get("skill_refs"))
        references = list(data.get("references") or [])
        frozen_source_id = recovered_workflow_id
        if replacing_workflow_id and execution_mode == "planned":
            source_workflow = self._workflow_snapshot(replacing_workflow_id)
            original_request = workflow_request_from_snapshot(self, source_workflow)
            references = original_request["references"]
            inherited_planned_inputs = source_workflow.payload.get("input_binding_ref") or original_request.get("input_binding_ref")
            frozen_source_id = replacing_workflow_id
        else:
            inherited_planned_inputs = data.get("input_binding_ref") if recovered_workflow_id else None
        if not frozen_source_id:
            references = _normalize_references([*list(task_revision.get("references") or []), *references])
        direct_source = self.artifacts.read_json(artifact_ref) if execution_mode == "direct" and artifact_ref else {}
        if direct_source.get("scheduled_archive_snapshot"):
            data["scheduled_archive_snapshot"] = direct_source["scheduled_archive_snapshot"]
        if direct_source and direct_source.get("execution_mode") != "direct":
            raise ValueError("direct restart requires a direct execution artifact")
        direct_references = {}
        if execution_mode == "direct":
            from pal.bunshin.direct_contract import capture_direct_references
            direct_references = (dict(direct_source.get("direct_reference_refs") or {}) if direct_source
                                 else capture_direct_references(self.artifacts, references))
        inherited_inputs = inherited_planned_inputs or direct_source.get("input_binding_ref")
        input_binding_ref = None
        if inherited_inputs:
            manifest = InputBindingManifest.from_payload(self.artifacts.read_json(inherited_inputs))
            if frozen_source_id and manifest.workflow_id != frozen_source_id:
                raise BoundInputError("inherited input binding belongs to a different workflow")
            input_binding_ref = self.artifacts.put_json(
                {**manifest.to_payload(), "workflow_id": workflow_id},
                artifact_type=INPUT_BINDING_MANIFEST_ARTIFACT,
                child_refs=((inherited_inputs["sha256"], "original_inputs"),),
            )
        elif not frozen_source_id:
            input_binding_ref = self._capture_input_binding(
                workflow_id=workflow_id, workspace=workspace, references=references,
                actor=actor, source_channel=source_channel,
            )
        request_payload = {
            "schema_version": "1",
            "workflow_id": workflow_id,
            "task_id": task_id,
            "task_revision_ref": task_revision_ref,
            "family_binding_ref": family_binding_ref,
            # Original request intent is only used when creating fresh
            # planning after cancellation. The resolved binding is the sole
            # endpoint authority for this workflow and execution replacement.
            **({"role_endpoints": dict(data["role_endpoints"])} if data.get("role_endpoints") and frozen_execution_source is None else {}),
            "operation": operation,
            "execution_mode": execution_mode,
            "memory_policy": memory_policy,
            "delivery_policy": delivery_policy,
            "channel_delivery_requested": channel_delivery_requested,
            **({"scheduled_run_id": data["scheduled_run_id"], "scheduled_request_fingerprint": data.get("scheduled_request_fingerprint"), "scheduled_task_name": str(data.get("scheduled_task_name") or "__PROACTIVE__"), "frozen_delivery_binding": delivery_binding,
                "discard_output": bool(data.get("discard_output"))} if data.get("scheduled_run_id") else {}),
            **({"scheduled_archive_snapshot": archive_identity(data["scheduled_archive_snapshot"])} if data.get("scheduled_archive_snapshot") else {}),
            "goal": raw_goal,
            "workflow_name": workflow_name,
            "requirements_ref": requirements_ref,
            "constraints": data.get("constraints") or [],
            "approved_evidence": list(data.get("approved_evidence") or []),
            **({"skill_refs": skill_refs} if skill_refs else {}),
            "workspace": portable_workspace(workspace),
            "references": references,
            "research_mode": research_mode.value,
            "input_artifact_ref": artifact_ref,
            **({"direct_reference_refs": direct_references} if direct_references else {}),
            "actor": actor,
            **({"recovered_from_workflow_id": frozen_source_id} if frozen_source_id else {}),
            **({"input_binding_ref": input_binding_ref.to_dict()} if input_binding_ref else {}),
        }
        request_ref = self.artifacts.put_json(
            request_payload,
            artifact_type="WorkflowRequestArtifact",
            provenance={"actor": actor, "source_channel": source_channel},
            child_refs=(
                (str(task_revision_ref["sha256"]), "task_revision"),
                (str(family_binding_ref["sha256"]), "family_binding"),
                *(((str(requirements_ref["sha256"]), "requirements"),) if requirements_ref else ()),
                *(((str(artifact_ref["sha256"]), "input"),) if artifact_ref else ()),
                *((ref["sha256"], "reference") for ref in direct_references.values()),
                *(((input_binding_ref.sha256, "input_binding"),) if input_binding_ref else ()),
            ),
        )
        from pal.bunshin.memory_binding import workflow_memory_binding
        with (
            workflow_memory_binding(self.runtime_root, self.repository, workflow_id),
            self.repository.transaction() as unit,
        ):
            if create_task is not None:
                match = unit.search.matching_workflow_task(
                    owner=str(task_payload["owner"]), profile_id=primary_profile_id,
                    workspace_key=str(task_payload["workspace_key"]), objective=str(task_payload["objective"]),
                )
                if match:
                    if unit.queries.has_nonterminal_workflows_for_task(match):
                        raise WorkflowRequestRejected("Task already has an active workflow or execution restart.")
                    raise WorkflowRequestRejected("A matching Task was created during workflow start. Retry with its Task title.")
                unit.transitions.dispatch_task_with_delivery(create_task, binding=delivery_binding)
            current_task = unit.snapshots.read_snapshot(AggregateType.TASK, task_id)
            if current_task is None or current_task.state != "ACTIVE":
                raise WorkflowRequestRejected("start_workflow requires an active task_id")
            if current_task.payload.get("task_revision_ref") != task_revision_ref:
                raise WorkflowRequestRejected("Task context changed during workflow start. Retry with its current context.")
            if replacing_workflow_id:
                source = unit.snapshots.read_snapshot(AggregateType.WORKFLOW, replacing_workflow_id)
                if (
                    source is None
                    or source.state != "RESTARTING"
                    or source.payload.get("task_id") != task_id
                    or source.payload.get("owner") != actor
                    or source.workflow_id == workflow_id
                ):
                    raise WorkflowRequestRejected("execution restart no longer owns this Task")
            if unit.queries.has_nonterminal_workflows_for_task(
                task_id, workflow_id=workflow_id, replacing_workflow_id=replacing_workflow_id,
            ):
                raise WorkflowRequestRejected(
                    "Task already has an active workflow or execution restart. Use the Task title with "
                    "status or control tools instead of starting another."
                )
            if recovered_workflow_id:
                latest = unit.search.latest_task_workflow(actor_id=actor, task_id=task_id)
                if not latest or latest["workflow_id"] != recovered_workflow_id or latest["workflow_state"] != "CANCELLED":
                    raise WorkflowRequestRejected("Task workflow changed during cancelled plan recovery")
            if unit.delivery_bindings.read_task_delivery(task_id) is None:
                unit.delivery_bindings.bind_task_delivery(task_id=task_id, binding=delivery_binding)
            result = unit.transitions.dispatch(
                ActionEnvelope(
                    action_type="CREATE_WORKFLOW",
                    workflow_id=workflow_id,
                    aggregate_type=AggregateType.WORKFLOW,
                    aggregate_id=workflow_id,
                    actor=actor,
                    source_channel=source_channel,
                    expected_version=0,
                    idempotency_key=f"create-workflow:{workflow_id}",
                    payload={
                        "request_ref": request_ref.to_dict(),
                        "task_id": task_id,
                        "workflow_name": workflow_name,
                        "task_revision_ref": task_revision_ref,
                        "family_binding_ref": family_binding_ref,
                        "operation": operation,
                        "execution_mode": execution_mode,
                        "memory_policy": memory_policy,
                        "delivery_policy": delivery_policy,
                        "channel_delivery_requested": channel_delivery_requested,
                        **({"scheduled_run_id": data["scheduled_run_id"], "scheduled_request_fingerprint": data.get("scheduled_request_fingerprint"), "scheduled_task_name": str(data.get("scheduled_task_name") or "__PROACTIVE__"), "frozen_delivery_binding": delivery_binding,
                            "discard_output": bool(data.get("discard_output"))} if data.get("scheduled_run_id") else {}),
                        "background_handoff": delivery_policy == "files",
                        "research_mode": research_mode.value,
                        "owner": actor,
                        "desired_state": "ACTIVE",
                        "orchestration_contract_version": "6",
                        **({"input_binding_ref": input_binding_ref.to_dict()} if input_binding_ref else {}),
                    },
                )
            )
        task_rows = self.repository.search.search_tasks(
            task_id=task_id,
            include_archived=True,
            limit=1,
        )
        return {
            "status": "created",
            "workflow_id": workflow_id,
            "task_id": task_id,
            "task_name": str(task_rows[0].get("title") or "") if task_rows else "",
            "workflow_name": workflow_name,
            "state": result.snapshot.state,
            "result_recipient": "channel" if channel_delivery_requested else "resident",
            "role_endpoints": role_endpoint_bindings(effective_binding),
            "request_ref": request_ref.to_dict(),
            "next_action": "manager_outbox_tick",
        }

    def _cancelled_plan_start_inputs(
        self, data: Mapping[str, Any], *, actor: str,
    ) -> tuple[str, dict[str, Any]]:
        task_id = str(data.get("task_id") or "").strip()
        if not task_id:
            raise WorkflowRequestRejected("restart_cancelled_plan requires the same Task")
        inherited_fields = ("goal", "constraints", "approved_evidence", "references", "skill_refs")
        if (
            (data.get("operation") or "new_requirement") != "new_requirement"
            or (data.get("execution_mode") or "planned") != "planned"
            or (data.get("research_mode") or "local_only") != "local_only"
            or any(data.get(name) for name in (*inherited_fields, "artifact_ref", "requirements_ref"))
            or data.get("task_spec") is not None
            or data.get("task_spec_file") is not None
        ):
            raise WorkflowRequestRejected("restart_cancelled_plan reuses the original workflow inputs; supply the Task only")
        latest = self.repository.search.latest_task_workflow(actor_id=actor, task_id=task_id)
        if not latest or latest["workflow_state"] != "CANCELLED":
            raise WorkflowRequestRejected("restart_cancelled_plan requires the Task's latest workflow to be cancelled")
        source = self._workflow_snapshot(str(latest["workflow_id"]))
        if not self._is_unapproved_plan(source):
            raise WorkflowRequestRejected("restart_cancelled_plan requires a workflow cancelled before plan acceptance")
        if data.get("workflow_id") == source.workflow_id:
            raise WorkflowRequestRejected("restart_cancelled_plan requires a new workflow identity")
        original = workflow_request_from_snapshot(self, source)
        revision_id = str(source.payload.get("architecture_revision_id") or "")
        ledger = original.get("requirements_ref")
        if revision_id:
            revision = self.repository.snapshots.read_snapshot(AggregateType.ARCHITECTURE_REVISION, revision_id)
            if revision is None or revision.workflow_id != source.workflow_id or not revision.payload.get("requirements_ref"):
                raise WorkflowRequestRejected("cancelled architecture revision has no recoverable task ledger")
            ledger = revision.payload["requirements_ref"]
        if not ledger:
            raise WorkflowRequestRejected("cancelled plan has no recoverable task ledger")
        return source.workflow_id, {
            **{name: original.get(name) for name in (*inherited_fields, "research_mode")},
            **({"role_endpoints": original["role_endpoints"]}
               if data.get("role_endpoints") is None and original.get("role_endpoints") else {}),
            "requirements_ref": ledger,
            "input_binding_ref": source.payload.get("input_binding_ref") or original.get("input_binding_ref"),
        }

    def _is_unapproved_plan(self, workflow: AggregateSnapshot) -> bool:
        return (
            workflow.payload.get("operation") == "new_requirement"
            and workflow.payload.get("execution_mode") != "direct"
            and not workflow.payload.get("execution_epoch_id")
            and not any(
                item.aggregate_type == AggregateType.ARCHITECTURE_REVISION and item.state == "ACCEPTED"
                for item in self.repository.queries.list_workflow_snapshots(workflow.workflow_id)
            )
        )

    def _capture_input_binding(
        self,
        *,
        workflow_id: str,
        workspace: Mapping[str, Any],
        references: Sequence[Any],
        actor: str,
        source_channel: str,
    ) -> ArtifactRef | None:
        """Capture the declared repo-relative input binding before dispatch.

        Validates every participating reference declaration, captures the
        immutable manifest against the task workspace repository root, and
        publishes it durably as an ``InputBindingManifestArtifact``.  Returns
        ``None`` when the workflow declares no repo-relative inputs, leaving
        intake exactly as before.  Any binding failure raises
        ``BoundInputError`` (a ``ValueError``) before the workflow request
        artifact is published or any workflow state exists.
        """
        declarations = declared_inputs_from_references(references)
        if not declarations:
            return None
        repo_path = str(workspace.get("repo_path") or "").strip()
        if not repo_path:
            raise BoundInputError(
                "declared repo-relative inputs require a task workspace repository"
            )
        manifest = capture_input_binding(
            repo_root=Path(repo_path),
            workflow_id=workflow_id,
            declarations=declarations,
            artifacts=self.artifacts,
        )
        return self.artifacts.put_json(
            manifest.to_payload(),
            artifact_type=INPUT_BINDING_MANIFEST_ARTIFACT,
            schema_version=INPUT_BINDING_SCHEMA_VERSION,
            provenance={
                "actor": actor,
                "source_channel": source_channel,
                "workflow_id": workflow_id,
            },
            child_refs=tuple(
                (record.content_ref.sha256, f"bound_input:{record.name}")
                for record in manifest.inputs
            ),
        )

    def _prepare_task_for_workflow(self, data: Mapping[str, Any]) -> tuple[str, ActionEnvelope | None]:
        goal = str(data.get("goal") or data.get("objective") or "").strip()
        profile = str(data.get("profile") or "").strip()
        if not profile:
            raise WorkflowRequestRejected("profile is required when no existing Task is selected")
        primary_profile = self.catalog.profile(profile)
        primary_profile_id = primary_profile.canonical_profile_id
        workspace = _normalize_workspace(data.get("workspace"))
        title = str(data.get("title") or goal or "Bunshin workflow").strip()
        workspace = managed_workspace(self.runtime_root, workspace, title, primary_profile.profile_group)
        if not workspace:
            raise WorkflowRequestRejected("workspace is required when no existing Task is selected")
        owner = str(data.get("actor") or "pal")
        selection = dict(owner=owner, profile_id=primary_profile_id, workspace_key=_workspace_key(workspace), objective=goal)
        match = self.repository.search.matching_workflow_task(**selection)
        if match:
            return match, None
        create_action = self._prepare_task_creation(
            {
                "title": title,
                "objective": goal,
                "profile": primary_profile_id,
                "workspace": workspace,
                "references": list(data.get("references") or []),
                "policies": dict(data.get("policies") or {}),
                "actor": owner,
                "source_channel": str(data.get("source_channel") or "local"),
            }
        )
        return create_action.aggregate_id, create_action

    def _publish_task_revision(
        self,
        *,
        task_id: str,
        revision: int,
        title: str,
        objective: str,
        primary_profile_id: str,
        family_id: str,
        family_binding_ref: Mapping[str, Any],
        workspace: Mapping[str, Any],
        references: list[Any],
        policies: Mapping[str, Any],
        actor: str,
        parent_ref: Mapping[str, Any] | None = None,
    ) -> ArtifactRef:
        child_refs: tuple[tuple[str, str], ...] = (
            (str(family_binding_ref["sha256"]), "family_binding"),
        )
        if parent_ref and parent_ref.get("sha256"):
            child_refs = (*child_refs, (str(parent_ref["sha256"]), "previous_revision"))
        return self.artifacts.put_json(
            {
                "schema_version": "2",
                "task_id": task_id,
                "revision": int(revision),
                "title": title,
                "objective": objective,
                "primary_profile_id": primary_profile_id,
                "family_id": family_id,
                "family_binding_ref": dict(family_binding_ref),
                "workspace": portable_workspace(workspace),
                "references": list(references),
                "policies": dict(policies),
            },
            artifact_type="TaskRevisionArtifact",
            schema_version="2",
            provenance={"actor": actor, "task_id": task_id},
            child_refs=child_refs,
        )

    def submit_artifact(self, request: Mapping[str, Any]) -> dict[str, Any]:
        data = dict(request)
        artifact_type = str(data.get("artifact_type") or "").strip()
        schema_version = str(data.get("schema_version") or "1")
        media_type = str(data.get("media_type") or "application/json")
        provenance = dict(data.get("provenance") or {})
        metadata = dict(data.get("metadata") or {})
        trusted = bool(data.get("trusted_internal_source"))
        if trusted:
            metadata["trusted_internal_source"] = True
        content = data.get("content")
        if media_type == "application/json":
            ref = self.artifacts.put_json(
                content,
                artifact_type=artifact_type,
                schema_version=schema_version,
                provenance=provenance,
                metadata=metadata,
            )
        else:
            if isinstance(content, str):
                raw = content.encode("utf-8")
            elif isinstance(content, bytes):
                raw = content
            else:
                raise WorkflowRequestRejected("non-JSON artifact content must be text or bytes")
            ref = self.artifacts.put_bytes(
                raw,
                artifact_type=artifact_type,
                schema_version=schema_version,
                media_type=media_type,
                provenance=provenance,
                metadata=metadata,
            )
        public_name = str(data.get("name") or "").strip()
        if public_name:
            self.repository.artifact_aliases.bind_artifact_alias(
                actor_id=str(data.get("actor") or "pal"),
                alias=public_name,
                artifact_sha256=ref.sha256,
            )
        return {
            "status": "published",
            "name": public_name,
            "artifact_type": artifact_type,
            "artifact_ref": ref.to_dict(),
        }

    def external_product_workflow(self, *, target: str, node_run_id: str, actor: str) -> str:
        # Public status exposes the waiting node/revision, never its parent ID.
        kind = {"node": AggregateType.DAG_NODE_RUN, "plan": AggregateType.ARCHITECTURE_REVISION}[target]
        record = self.repository.snapshots.read_snapshot(kind, node_run_id)
        if record is not None:
            workflow = self.repository.snapshots.read_snapshot(AggregateType.WORKFLOW, record.workflow_id)
            if workflow is not None and workflow.payload.get("owner") == actor:
                return record.workflow_id
        raise WorkflowRequestRejected("Unknown external product target; check target and node_run_id against the waiting plan or node")

    def resolve_task_selector(self, *, selector: str, actor: str) -> str:
        query = str(selector or "").strip()
        if not query:
            return ""
        candidates = list(
            self.repository.search.search_tasks(
                query=query,
                owner=actor,
                include_archived=False,
                limit=20,
            )
        )
        exact = [item for item in candidates if str(item.get("title") or "").casefold() == query.casefold()]
        selected = exact or candidates
        if len(selected) == 1:
            return str(selected[0]["task_id"])
        if not selected:
            raise WorkflowRequestRejected("No active Bunshin task matches task; use search_bunshin_tasks to find its exact title")
        raise WorkflowRequestRejected("Task name is ambiguous; use search_bunshin_tasks and supply the exact Task title")

    def resolve_task_workflow_selector(
        self,
        *,
        selector: str,
        actor: str,
        include_terminal: bool,
        include_restarting: bool = False,
    ) -> tuple[str, str]:
        """Resolve a public Task name to its single current workflow.

        Task names are the public semantic address. Workflow identities remain
        Manager-owned implementation details.
        """
        query = str(selector or "").strip()
        task_id = ""
        if query:
            task_id = self.resolve_task_selector(selector=query, actor=actor)
        else:
            active_tasks = self.repository.search.search_tasks(
                owner=actor,
                include_archived=False,
                limit=2,
            )
            if len(active_tasks) == 1:
                task_id = str(active_tasks[0].get("task_id") or "")
            elif len(active_tasks) > 1:
                raise WorkflowRequestRejected("Multiple active Tasks exist; supply the Task title.")
        if not task_id:
            raise WorkflowRequestRejected("No active Bunshin Task was found; use search_bunshin_tasks to find its exact title")

        workflows = self.repository.search.task_workflow_candidates(
            actor_id=actor,
            task_id=task_id,
            include_terminal=include_terminal,
            include_restarting=include_restarting,
        )
        active = tuple(
            item
            for item in workflows
            if str(item.get("workflow_state") or "")
            not in {"COMPLETED", "REJECTED", "CANCELLED", "RESTARTING"}
        )
        if len(active) > 1:
            raise ValueError(
                "Task/workflow invariant violated: one Task has multiple active workflows."
            )
        selected = active or (workflows[:1] if include_terminal or include_restarting else ())
        workflow_id = str(selected[0]["workflow_id"]) if selected else ""
        return task_id, workflow_id

    def resolve_artifact_name(self, *, name: str, actor: str) -> dict[str, Any]:
        record = self.repository.artifact_aliases.resolve_artifact_alias(
            actor_id=actor,
            alias=str(name or "").strip(),
        )
        if record is None:
            raise WorkflowRequestRejected("No submitted artifact matches artifact; supply the exact submitted artifact name")
        return _artifact_ref_from_record(record).to_dict()

    def workflow_status(self, workflow_id: str, *, view: str = "status") -> dict[str, Any]:
        return self.status_reader.workflow_status(workflow_id, view=view)

    def task_status(self, task_id: str, *, workflow_id: str = "", view: str = "status") -> dict[str, Any]:
        return self.status_reader.task_status(task_id, workflow_id=workflow_id, view=view)

    def render_human_review_markdown(
        self,
        revision: AggregateSnapshot,
    ) -> str:
        """Compile the complete current human-review document once."""

        manifest_ref = dict(revision.payload.get("architecture_manifest_ref") or {})
        record = self.repository.artifacts.read_artifact_record(
            str(manifest_ref.get("sha256") or "")
        )
        if not record or str(record.get("artifact_type") or "") != CONTRACT_ARTIFACT:
            raise ValueError(
                "human architecture review requires a ContractArtifact"
            )
        manifest = dict(self.artifacts.read_json(manifest_ref))
        requirements = validate_task_ledger(
            self.artifacts.read_json(
                dict(manifest.get("requirements_ref") or {})
            )
        )
        contract = dict(manifest.get("contract") or {})
        if self._workflow_uses_git_strategy(revision.workflow_id):
            markdown = compile_skeleton_markdown(
                {
                    **manifest,
                    "submission": software_contract_projection(contract),
                },
                requirements_payload=requirements,
            )
        else:
            markdown = compile_contract_markdown(
                contract,
                requirements_payload=requirements,
            )
        revision_markdown = task_revision_review_markdown(requirements)
        if revision_markdown:
            markdown = markdown.rstrip() + "\n\n" + revision_markdown
        replan_batch_value = revision.payload.get("replan_finding_batch_ref")
        if replan_batch_value:
            markdown = (
                compile_architecture_finding_markdown(
                    dict(self.artifacts.read_json(dict(replan_batch_value)))
                )
                + "\n"
                + markdown
            )
        return markdown

    def control_workflow(
        self,
        *,
        workflow_id: str,
        command: str,
        actor: str,
        source_channel: str,
        reason: str = "",
    ) -> dict[str, Any]:
        normalized = str(command).strip().lower()
        action_types = {"pause": "REQUEST_PAUSE", "cancel": "REQUEST_CANCEL"}
        if normalized not in action_types:
            raise WorkflowRequestRejected("workflow control command must be pause or cancel")
        coordinator = WorkflowCoordinator(self.repository)
        with self.repository.transaction() as connection:
            # The scheduler may advance a newly created workflow before this
            # write begins. Bind the expected version under the same writer.
            workflow = connection.snapshots.read_snapshot(AggregateType.WORKFLOW, workflow_id)
            if workflow is None:
                raise WorkflowRequestRejected("workflow not found; check the current Task with read_bunshin_task_status")
            result = connection.transitions.dispatch(
                ActionEnvelope(
                    action_type=action_types[normalized],
                    workflow_id=workflow_id,
                    aggregate_type=AggregateType.WORKFLOW,
                    aggregate_id=workflow_id,
                    actor=actor,
                    source_channel=source_channel,
                    expected_version=workflow.version,
                    idempotency_key=f"control:{workflow_id}:{workflow.version}:{normalized}",
                    payload={"reason": reason},
                ),
            )
            if normalized == "pause":
                coordinator.request_workflow_pause(
                    workflow_id=workflow_id,
                    unit_of_work=connection,
                )
            else:
                coordinator.request_workflow_cancel(
                    workflow_id=workflow_id,
                    unit_of_work=connection,
                )
        return {"status": "accepted", "workflow_id": workflow_id, "state": result.snapshot.state}

    def restart_execution_from_architecture(
        self,
        *,
        workflow_id: str,
        actor: str,
        source_channel: str,
        reason: str,
    ) -> dict[str, Any]:
        summary = str(reason or "").strip()
        if not summary:
            raise WorkflowRequestRejected("reason must be nonblank to restart execution")
        workflow = self._workflow_for_request(workflow_id)
        if "REQUEST_EXECUTION_RESTART" not in self.repository.transitions.legal_actions(
            AggregateType.WORKFLOW,
            workflow.state,
        ):
            raise WorkflowRequestRejected(f"workflow cannot restart execution from state {workflow.state}")
        if workflow.payload.get("execution_mode") == "direct":
            manifest_ref = dict(workflow.payload.get("direct_execution_ref") or {})
        else:
            revision = self._accepted_architecture_revision_for_restart(workflow)
            manifest_ref = dict(revision.payload.get("architecture_manifest_ref") or {})
        if not manifest_ref:
            raise WorkflowRequestRejected("workflow has no execution manifest to restart from")
        manifest = dict(self.artifacts.read_json(manifest_ref))
        requirements_ref = dict(manifest.get("requirements_ref") or {})
        if not requirements_ref:
            raise WorkflowRequestRejected("accepted architecture has no bound task ledger")
        if not workflow.payload.get("request_ref"):
            raise WorkflowRequestRejected("workflow has no request artifact to restart from")
        request = workflow_request_from_snapshot(self, workflow)
        task_id = str(workflow.payload.get("task_id") or request.get("task_id") or "")
        if not task_id:
            raise WorkflowRequestRejected("workflow has no Task binding")
        restart_request = {
            "task_id": task_id,
            "architecture_manifest_ref": manifest_ref,
            "requirements_ref": requirements_ref,
            "goal": str(request.get("goal") or ""),
            "research_mode": "none",
            "actor": actor,
            "reason": summary,
            "operation": "new_requirement" if request.get("execution_mode") == "direct" else "review_then_execute",
            "execution_mode": str(request.get("execution_mode") or "planned"),
            "references": list(request.get("references") or []),
            "reuse_candidates": False,
        }
        result = self.repository.transitions.dispatch(
            ActionEnvelope(
                action_type="REQUEST_EXECUTION_RESTART",
                workflow_id=workflow_id,
                aggregate_type=AggregateType.WORKFLOW,
                aggregate_id=workflow_id,
                actor=actor,
                source_channel=source_channel,
                expected_version=workflow.version,
                idempotency_key=f"restart-execution:{workflow_id}:{workflow.version}",
                payload={"restart_execution_request": restart_request},
            )
        )
        return {
            "status": "restart_requested",
            "workflow_id": workflow_id,
            "state": result.snapshot.state,
            "reason": summary,
            "architecture_review": "skipped" if request.get("execution_mode") == "direct" else "required",
            "module_identity_reuse": False,
            "next_action": "settle current workflow and create replacement workflow",
        }

    def resume_workflow(
        self,
        *,
        workflow_id: str,
        actor: str,
        source_channel: str,
    ) -> dict[str, Any]:
        workflow = self._workflow_for_request(workflow_id)
        if workflow.state == "PAUSED":
            with self.repository.transaction() as connection:
                result = (connection or self.repository).transitions.dispatch(
                    ActionEnvelope(
                        action_type="RESUME",
                        workflow_id=workflow_id,
                        aggregate_type=AggregateType.WORKFLOW,
                        aggregate_id=workflow_id,
                        actor=actor,
                        source_channel=source_channel,
                        expected_version=workflow.version,
                        idempotency_key=f"resume:{workflow_id}:{workflow.version}",
                    ),
                )
                WorkflowCoordinator(self.repository).resume_workflow(
                    workflow_id=workflow_id,
                    unit_of_work=connection,
                )
            return {"status": "resumed", "workflow_id": workflow_id, "state": result.snapshot.state}
        self.triage_orphaned_work_aggregates(
            workflow_id=workflow_id,
            actor=actor,
            source_channel=source_channel,
        )
        triaged = self._triage_candidates(workflow_id)
        if triaged:
            return {
                "status": "triage_requires_resolution",
                "workflow_id": workflow_id,
                "state": workflow.state,
                "triage": [_public_triage_candidate(item) for item in triaged],
                "next_legal_action": "resolve_triage",
            }
        return {
            "status": "not_resumable",
            "workflow_id": workflow_id,
            "state": workflow.state,
            "next_legal_actions": list(self.repository.transitions.legal_actions(AggregateType.WORKFLOW, workflow.state)),
        }

    def resolve_triage(
        self,
        *,
        workflow_id: str,
        actor: str,
        source_channel: str,
        resolution: str,
        subject: str = "",
    ) -> dict[str, Any]:
        summary = str(resolution or "").strip()
        if not summary:
            raise WorkflowRequestRejected("resolution must be nonblank to resolve triage")
        candidates = self._triage_candidates(workflow_id)
        if not candidates:
            raise WorkflowRequestRejected("workflow has no TRIAGE_REQUIRED item that can be resolved")
        selected = _select_triage_candidate(candidates, subject=subject)
        if (selected.aggregate_type == AggregateType.DAG_NODE_RUN
                and selected.payload.get("execution_mode") == "direct"
                and dict(selected.payload.get("blocker") or {}).get("kind") == "task_requirement"):
            from pal.bunshin.direct_execution import resolve_direct_task
            return resolve_direct_task(self, selected, answer=resolution, actor=actor, source_channel=source_channel)

        if (
            selected.aggregate_type == AggregateType.DAG_NODE_RUN
            and str(selected.payload.get("triage_resume_state") or "") == "REVIEW_SNAPSHOTTING"
            and dict(selected.payload.get("blocker") or {}).get("kind") == "no_progress"
            and dict(selected.payload.get("verification_artifact_ref") or {}).get("sha256")
        ):
            # Older terminal FAIL events predate exact pending-receipt indexing.
            # They cannot authorize replay as an uncommitted snapshot either.
            raise SubmissionInvariantError("pending checker settlement already has a committed verdict")
        resolution_payload: dict[str, Any] = {
            "triage_resolution": summary,
            "triage_resolution_kind": "manual",
        }
        if (
            selected.aggregate_type == AggregateType.ARCHITECTURE_REVISION
            and str(selected.payload.get("triage_resume_state") or "") == "REVIEW_QUEUED"
            and not selected.payload.get("requirements_ref")
            and selected.payload.get("architecture_manifest_ref")
        ):
            manifest = dict(
                self.artifacts.read_json(
                    dict(selected.payload["architecture_manifest_ref"])
                )
            )
            manifest_requirements_ref = dict(manifest.get("requirements_ref") or {})
            workflow = self._workflow_snapshot(workflow_id)
            request = workflow_request_from_snapshot(self, workflow)
            request_requirements_ref = dict(request.get("requirements_ref") or {})
            if not manifest_requirements_ref:
                raise WorkflowRequestRejected("imported architecture has no task-ledger binding")
            if request_requirements_ref != manifest_requirements_ref:
                raise WorkflowRequestRejected(
                    "cannot recover architecture review: workflow and skeleton task ledgers differ"
                )
            resolution_payload.update(
                {
                    "requirements_ref": manifest_requirements_ref,
                    "triage_repair": "restored_imported_architecture_requirements_binding",
                }
            )
        coordinator = WorkflowCoordinator(self.repository)
        from pal.bunshin.storage.role_attempts import UnprovenInteractionOutcome

        with self.repository.transaction() as connection:
            try:
                connection.role_attempts.reconcile_interrupted_interactions(
                    workflow_id, selected.aggregate_type.value, selected.aggregate_id,
                )
            except UnprovenInteractionOutcome as exc:
                raise ValueError(f"{exc} {self._unproven_interaction_recovery(workflow_id)}") from exc
            if selected.aggregate_type == AggregateType.DAG_NODE_RUN:
                from pal.bunshin.semantic_orchestration.dependency_repair_recovery import pending_repair_incarnation
                # Validate terminal blockers before RESOLVE_TRIAGE's ordinary
                # cleanup reducer removes the blocker from the projection.
                pending_repair_incarnation(self.repository, self.artifacts, selected)
            result = (connection or self.repository).transitions.dispatch(
                ActionEnvelope(
                    action_type="RESOLVE_TRIAGE",
                    workflow_id=workflow_id,
                    aggregate_type=selected.aggregate_type,
                    aggregate_id=selected.aggregate_id,
                    actor=actor,
                    source_channel=source_channel,
                    expected_version=selected.version,
                    idempotency_key=f"manual-resolve-triage:{selected.aggregate_id}:{selected.version}",
                    payload=resolution_payload,
                ),
            )
            if selected.aggregate_type == AggregateType.ARCHITECTURE_REVISION:
                coordinator.resolve_triage(
                    workflow_id=workflow_id,
                    plan=True,
                    unit_of_work=connection,
                )
            elif selected.aggregate_type == AggregateType.DAG_NODE_RUN:
                repair_incarnation = pending_repair_incarnation(self.repository, self.artifacts, result.snapshot)
                pending_checker_input = (
                    _pending_checker_settlement_input(self.repository, self.artifacts, result.snapshot)
                    if repair_incarnation is None and result.snapshot.state in {"REVIEW_QUIESCING", "REVIEW_SNAPSHOTTING"}
                    else ""
                )
                coordinator.resolve_triage(
                    workflow_id=workflow_id,
                    node_name=str(
                        selected.payload.get("module_name")
                        or selected.payload.get("unit_id")
                        or ""
                    ),
                    pending_checker_input_fingerprint=pending_checker_input,
                    pending_checker_generation=int(result.snapshot.payload.get("graph_generation") or 0),
                    pending_repair=repair_incarnation,
                    unit_of_work=connection,
                )
        return {
            "status": "triage_resolved",
            "workflow_id": workflow_id,
            "subject": _triage_subject(selected),
            "state": result.snapshot.state,
            "resolution": summary,
        }

    def _unproven_interaction_recovery(self, workflow_id: str) -> str:
        workflow = self._workflow_snapshot(workflow_id)
        restartable = "REQUEST_EXECUTION_RESTART" in self.repository.transitions.legal_actions(
            AggregateType.WORKFLOW, workflow.state,
        )
        if restartable and workflow.payload.get("execution_mode") != "direct":
            try:
                self._accepted_architecture_revision_for_restart(workflow)
            except ValueError:
                restartable = False
        if restartable:
            return "Check the original tool effect before using restart_bunshin_execution."
        cancel_first = ("Check the original tool effect, cancel this workflow with control_bunshin_workflow, "
                        "and wait for cancellation to finish.")
        if self._is_unapproved_plan(workflow):
            return (f"{cancel_first} Then use start_bunshin_workflow with the same Task and "
                    "restart_cancelled_plan=true to reuse its recorded requirements.")
        return (f"{cancel_first} Then use start_bunshin_workflow with the same Task. Supply the original "
                "goal and authoritative task specification or the original named artifact, as required by its operation.")

    def _triage_candidates(self, workflow_id: str) -> tuple[AggregateSnapshot, ...]:
        snapshots = self.repository.queries.list_workflow_snapshots(workflow_id)
        workflow = next(
            (
                item
                for item in snapshots
                if item.aggregate_type == AggregateType.WORKFLOW
                and item.aggregate_id == workflow_id
            ),
            None,
        )
        projection = self.repository.queries.read_workflow_projection(workflow_id) or {}
        active_lineage_ids = _active_workflow_lineage_ids(
            workflow,
            snapshots,
            active_aggregate_id=str(projection.get("active_aggregate_id") or ""),
        )
        return tuple(
            sorted(
                (
                    item
                    for item in snapshots
                    if item.state == "TRIAGE_REQUIRED"
                    and (
                        active_lineage_ids is None
                        or item.aggregate_id in active_lineage_ids
                    )
                    and "RESOLVE_TRIAGE"
                    in self.repository.transitions.legal_actions(item.aggregate_type, item.state)
                ),
                key=lambda item: (_triage_subject(item).casefold(), item.aggregate_type.value),
            )
        )

    def triage_orphaned_work_aggregates(
        self,
        *,
        workflow_id: str,
        actor: str,
        source_channel: str = "",
    ) -> list[dict[str, str]]:
        """Move worker-owned aggregates with no durable executor into triage."""

        normalized: list[dict[str, str]] = []
        snapshots = self.repository.queries.list_workflow_snapshots(workflow_id)
        workflow = next(
            (
                item
                for item in snapshots
                if item.aggregate_type == AggregateType.WORKFLOW
                and item.aggregate_id == workflow_id
            ),
            None,
        )
        projection = self.repository.queries.read_workflow_projection(workflow_id) or {}
        active_lineage_ids = _active_workflow_lineage_ids(
            workflow,
            snapshots,
            active_aggregate_id=str(projection.get("active_aggregate_id") or ""),
        )
        for item in snapshots:
            if active_lineage_ids is not None and item.aggregate_id not in active_lineage_ids:
                continue
            required_states = LIVENESS_REQUIRED_STATES.get(item.aggregate_type, frozenset())
            if item.state not in required_states:
                continue
            if self.repository.queries.aggregate_liveness_sources(
                workflow_id=workflow_id,
                aggregate_type=item.aggregate_type,
                aggregate_id=item.aggregate_id,
                lease_resource_key=str(item.payload.get("lease_resource_key") or ""),
            ):
                continue
            if "ENTER_TRIAGE" not in self.repository.transitions.legal_actions(
                item.aggregate_type,
                item.state,
            ):
                continue
            coordinator = WorkflowCoordinator(self.repository)
            with self.repository.transaction() as connection:
                result = (connection or self.repository).transitions.dispatch(
                    ActionEnvelope(
                        action_type="ENTER_TRIAGE",
                        workflow_id=workflow_id,
                        aggregate_type=item.aggregate_type,
                        aggregate_id=item.aggregate_id,
                        actor=actor,
                        source_channel=source_channel,
                        expected_version=item.version,
                        idempotency_key=(
                            f"orphaned-work:{item.aggregate_type.value}:"
                            f"{item.aggregate_id}:{item.version}"
                        ),
                        payload={
                            "blocker": {
                                "kind": "orphaned_worker",
                                "reason": (
                                    "worker-owned state has no live lease, pending outbox "
                                    "effect, or durable role assignment"
                                ),
                            }
                        },
                    ),
                )
                if item.aggregate_type == AggregateType.ARCHITECTURE_REVISION:
                    coordinator.require_plan_triage(
                        workflow_id=workflow_id,
                        unit_of_work=connection,
                    )
                elif item.aggregate_type == AggregateType.DAG_NODE_RUN:
                    coordinator.require_node_triage(
                        workflow_id=workflow_id,
                        node_name=str(
                            item.payload.get("module_name")
                            or item.payload.get("unit_id")
                            or ""
                        ),
                        unit_of_work=connection,
                    )
            normalized.append(
                {
                    "aggregate_type": result.snapshot.aggregate_type.value,
                    "aggregate_id": result.snapshot.aggregate_id,
                    "previous_state": item.state,
                }
            )
        return normalized

    def submit_human_decision(self, request: Mapping[str, Any]) -> dict[str, Any]:
        data = dict(request)
        decision = str(data.get("decision") or "").strip().lower()
        if decision not in {"accept", "edit", "reject"}:
            raise WorkflowRequestRejected("human decision must be accept, edit, or reject")
        if decision == "edit":
            if not str(data.get("edit_instruction") or "").strip():
                raise WorkflowRequestRejected("architecture edit requires edit_instruction")
        elif data.get("edit_instruction"):
            raise WorkflowRequestRejected("edit_instruction is valid only for decision=edit")
        token = str(data.get("decision_token") or "")
        if not token:
            token = self.repository.human_decisions.reissue_human_decision_token(
                workflow_id=str(data.get("workflow_id") or ""),
                actor_id=str(data.get("actor") or ""),
            )
        token_record = self.repository.human_decisions.inspect_human_decision_token(token)
        if token_record is None:
            raise ValueError("unknown human decision token")
        if str(token_record.get("status") or "") != "issued":
            raise ValueError("human decision token is stale or already consumed")
        revision_id = str(token_record["architecture_revision_id"])
        workflow_id = str(token_record["workflow_id"])
        revision = self.repository.snapshots.read_snapshot(AggregateType.ARCHITECTURE_REVISION, revision_id)
        if revision is None:
            raise ValueError("architecture revision does not exist")
        manifest_sha = str(token_record["manifest_sha"])
        record = self.repository.artifacts.read_artifact_record(manifest_sha)
        if record is None:
            raise ValueError("human decision artifact does not exist")
        action_types = {"accept": "HUMAN_ACCEPT", "edit": "HUMAN_EDIT", "reject": "HUMAN_REJECT"}
        if decision not in action_types:
            raise ValueError("architecture decision must be accept, edit, or reject")
        manifest_ref = _artifact_ref_from_record(record).to_dict()
        if decision == "accept":
            artifact = dict(self.artifacts.read_json(manifest_ref))
            graph = dict(artifact.get("graph_ir") or {})
            if graph and str(graph.get("graph_id") or "") != workflow_id:
                # Reject before token consumption or ACCEPTED publication so
                # the supported Edit/resubmission path remains available.
                raise ValueError(
                    "imported architecture GraphIR belongs to another workflow; "
                    "choose Edit and resubmit through the Architect before acceptance"
                )
        payload: dict[str, Any] = {
            "decision_token": token,
            "architecture_manifest_ref": manifest_ref,
        }
        if decision == "edit":
            instruction = str(data.get("edit_instruction") or "").strip()
            edit_ref = self.artifacts.put_json(
                {
                    "instruction": instruction,
                },
                artifact_type="ArchitectureEditInstructionArtifact",
                provenance={"actor": data.get("actor"), "source_channel": data.get("source_channel")},
                child_refs=((manifest_sha, "revises"),),
            )
            payload["edit_instruction_ref"] = edit_ref.to_dict()
        with self.repository.transaction() as connection:
            result = (connection or self.repository).transitions.dispatch(
                ActionEnvelope(
                    action_type=action_types[decision],
                    workflow_id=workflow_id,
                    aggregate_type=AggregateType.ARCHITECTURE_REVISION,
                    aggregate_id=revision_id,
                    actor=str(data.get("actor") or ""),
                    source_channel=str(data.get("source_channel") or ""),
                    expected_version=revision.version,
                    idempotency_key=f"human-decision:{token}",
                    payload=payload,
                ),
            )
            WorkflowCoordinator(self.repository).transition_plan(
                workflow_id=workflow_id,
                action=(
                    CycleAction.HUMAN_ACCEPTED
                    if decision == "accept"
                    else CycleAction.HUMAN_EDITED
                    if decision == "edit"
                    else CycleAction.HUMAN_REJECTED
                ),
                unit_of_work=connection,
            )
        return {
            "status": "accepted",
            "workflow_id": workflow_id,
            "revision_id": revision_id,
            "state": result.snapshot.state,
        }

    def append_architect_clarification(self, request: Mapping[str, Any]) -> dict[str, Any]:
        """Append exact Manager-observed user communication to the task ledger."""

        data = dict(request)
        workflow_id = str(data.get("workflow_id") or "").strip()
        revision_id = str(data.get("architecture_revision_id") or "").strip()
        worker_id = str(data.get("worker_id") or "").strip()
        clarification_id = str(data.get("clarification_id") or "").strip()
        if not workflow_id or not revision_id or not worker_id or not clarification_id:
            raise ValueError(
                "architect clarification requires workflow, revision, worker, and clarification ids"
            )
        revision = self.repository.snapshots.read_snapshot(
            AggregateType.ARCHITECTURE_REVISION,
            revision_id,
        )
        if revision is None or revision.workflow_id != workflow_id:
            raise ValueError("architect clarification target does not exist")
        if revision.state != "ARCHITECT_RUNNING":
            raise ValueError(
                "architect clarification requires an active ARCHITECT_RUNNING revision"
            )
        if str(revision.payload.get("active_worker_id") or "") != worker_id:
            raise ValueError("architect clarification worker is stale")
        prior_clarification_id = str(
            revision.payload.get("task_revision_clarification_id") or ""
        )
        observed_at = str(data.get("observed_at") or datetime.now(UTC).isoformat())
        if prior_clarification_id == clarification_id:
            # Delivery retries retain the identity of the first durable answer.
            observed_at = str(dict(revision.payload.get("last_task_revision") or {})["observed_at"])
        authority = TaskRevisionAuthority.model_validate(
            {
                "title": str(data.get("title") or "").strip(),
                "question": str(data.get("question") or ""),
                "answer": str(data.get("answer") or ""),
                "observed_at": observed_at,
                "origin": "architect_user_clarification",
            }
        )
        revision_digest = hashlib.sha256(
            json.dumps(
                authority.model_dump(mode="json"),
                ensure_ascii=False,
                sort_keys=True,
                separators=(",", ":"),
            ).encode("utf-8")
        ).hexdigest()
        if prior_clarification_id == clarification_id:
            if str(revision.payload.get("last_task_revision_digest") or "") != revision_digest:
                raise ValueError(
                    "clarification id was already recorded with a different answer"
                )
            return {
                "appended": True,
                "sequence": int(revision.payload.get("task_revision_sequence") or 0),
                "requirements_ref": dict(revision.payload["requirements_ref"]),
                "duplicate": True,
            }
        next_ref = self.task_ledger.append_revision(
            base_ref=dict(revision.payload.get("requirements_ref") or {}),
            authority=authority,
            actor="bunshin-manager",
            source_channel="user_clarification",
        )
        task_revision_sequence = len(
            list(
                dict(self.artifacts.read_json(next_ref)).get("revisions")
                or []
            )
        )
        result = self.repository.transitions.dispatch(
            ActionEnvelope(
                action_type="TASK_REVISION_APPENDED",
                workflow_id=workflow_id,
                aggregate_type=AggregateType.ARCHITECTURE_REVISION,
                aggregate_id=revision_id,
                actor="bunshin-manager",
                expected_version=revision.version,
                idempotency_key=(
                    f"architect-clarification:{clarification_id}"
                ),
                payload={
                    "requirements_ref": next_ref.to_dict(),
                    "task_revision": authority.model_dump(mode="json"),
                    "task_revision_digest": revision_digest,
                    "task_revision_clarification_id": clarification_id,
                    "task_revision_sequence": task_revision_sequence,
                },
            )
        )
        return {
            "appended": True,
            "sequence": int(result.snapshot.payload.get("task_revision_sequence") or 0),
            "requirements_ref": dict(result.snapshot.payload["requirements_ref"]),
        }

    def archive_workflow(self, *, workflow_id: str, actor: str, reason: str = "") -> dict[str, Any]:
        workflow = self._workflow_for_request(workflow_id)
        if workflow.state not in {"COMPLETED", "REJECTED", "CANCELLED"}:
            raise WorkflowRequestRejected("only terminal V2 workflows can be archived")
        already_archived = bool(workflow.payload.get("archived"))
        if not already_archived:
            workflow = self.repository.transitions.dispatch(
                ActionEnvelope(
                    action_type="ARCHIVE",
                    workflow_id=workflow_id,
                    aggregate_type=AggregateType.WORKFLOW,
                    aggregate_id=workflow_id,
                    actor=actor,
                    expected_version=workflow.version,
                    idempotency_key=f"archive:{workflow_id}",
                    payload={"archived": True, "archive_reason": reason},
                )
            ).snapshot
        task = self.repository.snapshots.read_snapshot(AggregateType.TASK, str(workflow.payload.get("task_id") or ""))
        return {"status": "archived", "workflow_id": workflow_id, "state": workflow.state,
                "archived": True, "already_archived": already_archived, "archive_scope": "workflow",
                "task_state": task.state if task is not None else "unknown"}

    def _workflow_for_request(self, workflow_id: str) -> AggregateSnapshot:
        """Only for admission, before a command can have changed workflow state."""
        workflow = self.repository.snapshots.read_snapshot(AggregateType.WORKFLOW, workflow_id)
        if workflow is None:
            raise WorkflowRequestRejected("workflow not found; check the current Task with read_bunshin_task_status")
        return workflow

    def _workflow_snapshot(self, workflow_id: str) -> AggregateSnapshot:
        workflow = self.repository.snapshots.read_snapshot(AggregateType.WORKFLOW, workflow_id)
        if workflow is None:
            raise ValueError(f"workflow not found: {workflow_id}")
        return workflow

    def _accepted_architecture_revision_for_restart(
        self,
        workflow: AggregateSnapshot,
    ) -> AggregateSnapshot:
        snapshots = self.repository.queries.list_workflow_snapshots(workflow.workflow_id)
        accepted = tuple(
            item
            for item in snapshots
            if item.aggregate_type == AggregateType.ARCHITECTURE_REVISION
            and item.state == "ACCEPTED"
            and item.payload.get("architecture_manifest_ref")
        )
        preferred_id = str(workflow.payload.get("architecture_revision_id") or "")
        preferred = next(
            (item for item in accepted if item.aggregate_id == preferred_id),
            None,
        )
        if preferred is not None:
            return preferred
        epoch_id = str(workflow.payload.get("execution_epoch_id") or "")
        epoch = (
            self.repository.snapshots.read_snapshot(AggregateType.EXECUTION_EPOCH, epoch_id)
            if epoch_id
            else None
        )
        epoch_manifest_sha = str(
            dict((epoch.payload if epoch is not None else {}).get("architecture_manifest_ref") or {}).get(
                "sha256"
            )
            or ""
        )
        matching_epoch = tuple(
            item
            for item in accepted
            if str(dict(item.payload.get("architecture_manifest_ref") or {}).get("sha256") or "")
            == epoch_manifest_sha
        )
        if len(matching_epoch) == 1:
            return matching_epoch[0]
        if len(accepted) == 1:
            return accepted[0]
        if not accepted:
            raise WorkflowRequestRejected("workflow has no accepted architecture to restart from")
        raise WorkflowRequestRejected(
            "workflow has several accepted architecture revisions and no unique active revision"
        )

    def _validate_external_architecture_ref(
        self,
        artifact_ref: Mapping[str, Any],
        *,
        trusted_required: bool,
        family_binding_ref: Mapping[str, Any],
    ) -> None:
        record = self.repository.artifacts.read_artifact_record(str(artifact_ref.get("sha256") or ""))
        if record is None or not record.get("durable"):
            raise WorkflowRequestRejected("external artifact is not durable")
        if trusted_required and not bool(dict(record.get("metadata") or {}).get("trusted_internal_source")):
            raise WorkflowRequestRejected("execute_trusted requires an internally trusted artifact source")
        artifact_type = str(record.get("artifact_type") or "")
        if artifact_type != CONTRACT_ARTIFACT:
            raise WorkflowRequestRejected("external execution requires a ContractArtifact")
        artifact = dict(
            self.artifacts.read_json(_artifact_ref_from_record(record))
        )
        contract = dict(artifact.get("contract") or {})
        contract_schema = str(artifact.get("contract_schema") or "")
        binding = dict(
            self.artifacts.read_json(dict(family_binding_ref))
        )
        validate_family_binding_payload(binding)
        architecture_binding = dict(
            binding.get("architecture_definition") or {}
        )
        expected_schema = str(
            architecture_binding.get("specialization_id") or ""
        )
        if contract_schema != expected_schema:
            raise WorkflowRequestRejected(
                f"{binding.get('family_id')} requires architecture "
                f"specialization {expected_schema}"
            )
        schema_payload = self.artifacts.read_json(
            dict(architecture_binding.get("schema_ref") or {})
        )
        template_payload = self.artifacts.read_json(
            dict(architecture_binding.get("template_ref") or {})
        )
        satellite_template_payload = self.artifacts.read_json(
            dict(architecture_binding.get("satellite_template_ref") or {})
        )
        definition = compiled_architecture_definition_from_mapping(
            {
                **architecture_binding,
                "schema": dict(schema_payload),
                "template": str(
                    dict(template_payload).get("template") or ""
                ),
                "graph_satellite_template": str(
                    dict(satellite_template_payload).get("template") or ""
                ),
                "example": {},
            }
        )
        validate_contract_payload(contract, definition=definition)
        requirements_ref = dict(artifact.get("requirements_ref") or {})
        requirements_record = self.repository.artifacts.read_artifact_record(
            str(requirements_ref.get("sha256") or "")
        )
        if requirements_record is None or not requirements_record.get("durable"):
            raise WorkflowRequestRejected(
                "ContractArtifact has no durable requirements_ref"
            )
        if (
            family_execution_adapter(binding.get("execution_adapter"))
            == SOFTWARE_GIT_ADAPTER
        ):
            bundle_ref = dict(artifact.get("git_bundle_ref") or {})
            bundle_record = self.repository.artifacts.read_artifact_record(
                str(bundle_ref.get("sha256") or "")
            )
            if bundle_record is None or not bundle_record.get("durable"):
                raise WorkflowRequestRejected(
                    "software ContractArtifact has no durable git_bundle_ref"
                )
            projected = {
                **artifact,
                "submission": software_contract_projection(contract),
            }
            review_workspace = self.skeleton.provision_review_worktree(
                artifact=projected,
                review_name=f"external-{str(record['sha256'])[:16]}",
            )
            try:
                requirements = self.artifacts.read_json(requirements_ref)
                review = review_architecture_skeleton(
                    projected,
                    worktree=review_workspace.worktree,
                    requirements_payload=requirements,
                )
            finally:
                review_workspace.cleanup()
            if review.verdict != "PASS":
                raise WorkflowRequestRejected(
                    "external software ContractArtifact failed mechanical "
                    "declaration validation"
                )

    def _workflow_uses_git_strategy(self, workflow_id: str) -> bool:
        workflow = self.repository.snapshots.read_snapshot(
            AggregateType.WORKFLOW,
            workflow_id,
        )
        if workflow is None:
            raise ValueError(
                f"workflow not found while resolving execution strategy: "
                f"{workflow_id}"
            )
        binding_ref = dict(
            workflow.payload.get("family_binding_ref") or {}
        )
        if not binding_ref.get("sha256"):
            raise ValueError(
                "workflow has no pinned FamilyBindingArtifact"
            )
        binding = dict(self.artifacts.read_json(binding_ref))
        validate_family_binding_payload(binding)
        return (
            family_execution_adapter(binding.get("execution_adapter"))
            == SOFTWARE_GIT_ADAPTER
        )


def workflow_request_from_snapshot(
    service: BunshinWorkflowService,
    workflow: AggregateSnapshot,
) -> dict[str, Any]:
    request_ref = dict(workflow.payload.get("request_ref") or {})
    if not request_ref:
        raise ValueError("workflow has no request artifact")
    request = dict(service.artifacts.read_json(request_ref))
    request["workspace"] = resolve_workspace(service.runtime_root, _normalize_workspace(request.get("workspace")))
    request["references"] = _normalize_references(request.get("references"))
    request["skill_refs"] = _normalize_skill_refs(request.get("skill_refs"))
    return request


def _validate_start_workflow_shape(data: Mapping[str, Any]) -> None:
    if "restart_cancelled_plan" in data and not isinstance(data["restart_cancelled_plan"], bool):
        raise WorkflowRequestRejected("restart_cancelled_plan must be a boolean")
    if "source_files" in data:
        raise WorkflowRequestRejected(
            "source_files was removed; supply task_spec or one task_spec_file"
        )
    workspace = data.get("workspace")
    if workspace is not None and not isinstance(workspace, Mapping):
        raise WorkflowRequestRejected("workflow workspace must be an object")
    endpoints = data.get("role_endpoints")
    if endpoints is not None and (
        not isinstance(endpoints, Mapping)
        or any(not isinstance(role, str) or not isinstance(endpoint, str) or not endpoint.strip()
               for role, endpoint in endpoints.items())
    ):
        raise WorkflowRequestRejected("workflow role_endpoints must be an object mapping roles to non-empty LLM endpoint IDs")
    for field_name in (
        "constraints",
        "approved_evidence",
        "references",
        "skill_refs",
    ):
        value = data.get(field_name)
        if value is not None and not isinstance(value, (list, tuple)):
            raise WorkflowRequestRejected(f"workflow {field_name} must be an array")
    forbidden = {"sections", "requirements", "strengths", "requirement_files"}.intersection(data)
    if forbidden:
        raise WorkflowRequestRejected(
            "V2 workflow input no longer accepts normalized Requirements fields: "
            + ", ".join(sorted(forbidden))
        )
    delivery_binding = data.get("delivery_binding")
    if delivery_binding is not None and not isinstance(delivery_binding, Mapping):
        raise WorkflowRequestRejected("workflow delivery_binding must be an object")
    task_spec = data.get("task_spec")
    if task_spec is not None and not isinstance(task_spec, Mapping):
        raise WorkflowRequestRejected("workflow task_spec must be an object")
    task_spec_file = data.get("task_spec_file")
    if task_spec_file is not None and (not isinstance(task_spec_file, str) or not task_spec_file.strip()):
        raise WorkflowRequestRejected("workflow task_spec_file must be a non-empty path string")










def _artifact_ref_mapping(value: Any) -> dict[str, Any]:
    if isinstance(value, Mapping) and value.get("sha256"):
        return dict(value)
    return {}


def _workspace_key(workspace: Mapping[str, Any]) -> str:
    if workspace.get("managed_git"):
        return "managed_git:" + portable_workspace(workspace)["workspace_id"]
    for key in ("repo_path", "project_name", "root", "path"):
        value = str(workspace.get(key) or "").strip()
        if value:
            return value
    return str(workspace.get("kind") or "workspace")


def _artifact_ref_from_record(record: Mapping[str, Any]) -> ArtifactRef:
    return ArtifactRef(
        sha256=str(record["sha256"]),
        artifact_type=str(record["artifact_type"]),
        schema_version=str(record["schema_version"]),
        media_type=str(record["media_type"]),
        byte_size=int(record["byte_size"]),
        durable=bool(record["durable"]),
    )




def _active_workflow_lineage_ids(
    workflow: AggregateSnapshot | None,
    snapshots: Iterable[AggregateSnapshot],
    *,
    active_aggregate_id: str = "",
) -> set[str] | None:
    """Return the aggregates that still own live Workflow state.

    Historic epochs and their nodes remain durable audit records, but a linked
    successor retires their liveness and operator-triage ownership. ``None``
    keeps the fallback for imported/test Workflows with no lineage pointers.
    """

    if workflow is None:
        return None
    execution_id = str(workflow.payload.get("execution_epoch_id") or "")
    architecture_id = str(workflow.payload.get("architecture_revision_id") or "")
    if not execution_id and not architecture_id:
        return None

    items = tuple(snapshots)
    result = {workflow.aggregate_id}
    if active_aggregate_id:
        result.add(active_aggregate_id)
    if architecture_id:
        result.add(architecture_id)
    if execution_id:
        result.add(execution_id)
        execution = next(
            (
                item
                for item in items
                if item.aggregate_type == AggregateType.EXECUTION_EPOCH
                and item.aggregate_id == execution_id
            ),
            None,
        )
        if execution is not None:
            replan_revision_id = str(
                execution.payload.get("active_replan_revision_id") or ""
            )
            if replan_revision_id:
                result.add(replan_revision_id)
        result.update(
            item.aggregate_id
            for item in items
            if item.aggregate_type == AggregateType.DAG_NODE_RUN
            and str(item.payload.get("epoch_id") or "") == execution_id
        )
    return result


def _select_triage_candidate(
    candidates: tuple[AggregateSnapshot, ...],
    *,
    subject: str,
) -> AggregateSnapshot:
    query = " ".join(str(subject or "").split()).casefold()
    if not query:
        if len(candidates) == 1:
            return candidates[0]
        raise WorkflowRequestRejected(
            "multiple TRIAGE_REQUIRED items exist; use read_bunshin_task_status and supply the exact subject"
        )
    exact = tuple(
        item
        for item in candidates
        if _triage_subject(item).casefold() == query
    )
    if len(exact) == 1:
        return exact[0]
    if len(exact) > 1:
        raise WorkflowRequestRejected(
            "triage subject is ambiguous; inspect the TRIAGE_REQUIRED items before retrying"
        )
    raise WorkflowRequestRejected(
        "no TRIAGE_REQUIRED item matches subject; use the exact subject from read_bunshin_task_status"
    )


def _pending_checker_settlement_input(
    repository: BunshinRepository,
    artifacts: ContentAddressedArtifactStore,
    node: AggregateSnapshot,
) -> str:
    """Validate the already-submitted check before restoring its logical cursor.

    Public triage resolution may resume a snapshot, rather than start another
    verifier. A durable settled role receipt is the authority for that case;
    READY alone never authorizes a checker verdict.
    """

    pending_value = dict(node.payload.get("pending_verification_ref") or {})
    if not pending_value.get("sha256"):
        raise SubmissionInvariantError("pending checker settlement has no durable pending submission")
    if repository.queries.read_verification_settlement_ref(node.aggregate_id, str(pending_value["sha256"])):
        raise SubmissionInvariantError("pending checker settlement already has a committed verdict")
    pending = dict(artifacts.read_json(pending_value))
    candidate = dict(node.payload.get("candidate_ref") or {})
    if (
        not candidate.get("sha256")
        or dict(pending.get("candidate_ref") or {}).get("sha256") != candidate["sha256"]
        or not str(pending.get("candidate_digest") or "")
        or str(pending.get("candidate_digest")) != str(node.payload.get("candidate_digest") or "")
    ):
        raise SubmissionInvariantError("pending checker settlement candidate binding is stale or missing")
    artifacts.read_json(candidate)
    if (
        str(pending.get("role_assignment_id") or "") != str(node.payload.get("role_assignment_id") or "")
        or str(pending.get("role_submission_payload_hash") or "") != str(node.payload.get("role_submission_payload_hash") or "")
    ):
        raise SubmissionInvariantError("pending checker settlement is not the node's submitted verifier assignment")
    assignment = repository.role_assignments.read_role_assignment(str(pending.get("role_assignment_id") or ""))
    if assignment is None or any(
        str(assignment.get(key) or "") != value
        for key, value in {
            "workflow_id": node.workflow_id,
            "aggregate_type": AggregateType.DAG_NODE_RUN.value,
            "aggregate_id": node.aggregate_id,
            "role": "verifier",
            "mode": "module",
            "state": "settled",
            "session_id": str(pending.get("invocation_id") or ""),
        }.items()
    ):
        raise SubmissionInvariantError("pending checker settlement has no matching settled verifier receipt")
    if int(dict(assignment.get("execution_spec") or {}).get("evaluation_generation") or 0) != int(
        node.payload.get("verifier_evaluation_generation") or 0
    ):
        raise SubmissionInvariantError("pending checker settlement belongs to a stale verifier evaluation")
    submission_ref = dict(pending.get("submission_ref") or {})
    receipt_ref = dict(assignment.get("submission_artifact_ref") or {})
    payload_hash = str(pending.get("role_submission_payload_hash") or "")
    if (
        not submission_ref.get("sha256")
        or submission_ref.get("sha256") != receipt_ref.get("sha256")
        or not payload_hash
        or payload_hash != str(assignment.get("submission_payload_hash") or "")
        or dict(pending.get("submission") or {}) != dict(artifacts.read_json(receipt_ref))
    ):
        raise SubmissionInvariantError("pending checker settlement does not match its immutable verifier submission")
    return f"pending-checker-settlement:{pending_value['sha256']}"
