from __future__ import annotations
from pal.bunshin.artifacts import ArtifactRef
import asyncio
from dataclasses import dataclass
from pal.bunshin.background_assignments import BackgroundAssignments
from pal.bunshin.storage.role_assignments import semantic_business_lease
from typing import Any
from pal.bunshin.contracts import AggregateSnapshot, AggregateType, DeferredEffectError, SubmissionInvariantError
from pal.bunshin.role_protocol import RoleAssignmentState
from pal.bunshin.semantic_orchestration.role_environment import _role_submission_kind
from pal.bunshin.harnesses import NATIVE_ROLE_HARNESS_ID
from pal.shared import BunshinInvocationPack
from pal.bunshin.repository import BunshinRepository
from pal.bunshin.role_contracts import RoleActivation
from typing import Mapping
from pal.bunshin.role_runtime import RoleSupervisor
import contextlib
from pal.bunshin.semantic_orchestration.role_leases import RoleLeases
from pal.bunshin.semantic_orchestration.attempt_models import RoleAttemptRequest, AttemptReplay
from pal.bunshin.semantic_orchestration.attempt_workspace_preparation import WorkspacePreparation
from pal.bunshin.semantic_orchestration.attempt_verifier_context import VerifierContext
from pal.bunshin.semantic_orchestration.attempt_reference_binding import ReferenceBinding
from pal.bunshin.semantic_orchestration.attempt_prompt_construction import PromptConstruction
from pal.bunshin.semantic_orchestration.attempt_playbook_binding import PlaybookBinding
from pal.bunshin.semantic_orchestration.attempt_tool_policy import ToolPolicy
from pal.bunshin.semantic_orchestration.attempt_assignment_reuse import AssignmentReuse
from pal.bunshin.semantic_orchestration.attempt_role_session import RoleSession
from pal.bunshin.semantic_orchestration.attempt_harness_binding import HarnessBinding
from pal.bunshin.semantic_orchestration.attempt_assignment_replay import AssignmentReplay
from pal.bunshin.semantic_orchestration.attempt_admission import AttemptAdmission
from pal.bunshin.semantic_orchestration.attempt_pack import AttemptPack
from pal.bunshin.semantic_orchestration.attempt_publication import AttemptPublication
from pal.bunshin.semantic_orchestration.attempt_worker_execution import WorkerExecution
from pal.bunshin.semantic_orchestration.attempt_process_result import ProcessResult
from pal.bunshin.semantic_orchestration.attempt_terminal_validation import TerminalValidation
from pal.bunshin.semantic_orchestration.attempt_completion import AttemptCompletion


@dataclass
class AttemptExecution:
    workspace_preparation: WorkspacePreparation
    verifier_context: VerifierContext
    reference_binding: ReferenceBinding
    prompt_construction: PromptConstruction
    playbook_binding: PlaybookBinding
    tool_policy: ToolPolicy
    assignment_reuse: AssignmentReuse
    role_session: RoleSession
    harness_binding: HarnessBinding
    assignment_replay: AssignmentReplay
    attempt_admission: AttemptAdmission
    attempt_pack: AttemptPack
    attempt_publication: AttemptPublication
    worker_execution: WorkerExecution
    process_result: ProcessResult
    terminal_validation: TerminalValidation
    attempt_completion: AttemptCompletion
    repository: BunshinRepository
    role_leases: RoleLeases
    supervisor: RoleSupervisor
    background: BackgroundAssignments | None = None

    def existing_assignment(self, effect: Mapping[str, Any], snapshot: AggregateSnapshot,
                            activation: RoleActivation) -> dict[str, Any] | None:
        retries = self.assignment_reuse.assignment_retries
        assignment = retries.retry_assignment_for_effect(
            effect, snapshot=snapshot, role=activation.role.value, mode=activation.mode.value,
            submission_kind=_role_submission_kind(activation, contract_authoring=False),
        )
        if assignment is not None and retries.role_assignment_attempt_is_live(assignment):
            raise DeferredEffectError("role assignment already has a live process attempt")
        if assignment is not None:
            self.repository.role_maintenance.reconcile_retired_role_checkpoint(
                str(assignment["session_id"]),
            )
            self.assignment_replay.role_checkpoints.require_success_receipt(assignment)
        return assignment

    def retained_role_prompt(self, effect: Mapping[str, Any], snapshot: AggregateSnapshot,
                             activation: RoleActivation) -> BunshinInvocationPack | None:
        """Expose an existing role's binding to wrappers before they provision resources."""
        assignment = self.existing_assignment(effect, snapshot, activation)
        if assignment is None:
            return None
        session_id = str(snapshot.payload.get("active_worker_id") or "")
        if session_id and assignment.get("session_id") != session_id:
            raise SubmissionInvariantError("retained role assignment belongs to a different session")
        checkpoints = self.assignment_replay.role_checkpoints
        if assignment["state"] in {RoleAssignmentState.RESULT_RECORDED.value, RoleAssignmentState.SETTLED.value}:
            ref = checkpoints.durable_assignment_prompt_ref(assignment)
            if ref is None:
                raise SubmissionInvariantError("durable role receipt lost its original prompt binding")
        else:
            ref = checkpoints.retry_assignment_prompt_ref(assignment, harness_id=NATIVE_ROLE_HARNESS_ID)
        return BunshinInvocationPack.from_dict(dict(checkpoints.artifacts.read_json(ref))) if ref is not None else None

    async def run_profile(
        self,
        *,
        effect: Mapping[str, Any],
        snapshot: AggregateSnapshot,
        invocation_id: str,
        lease_resource: str,
        fencing_token: int,
        profile: str,
        activation: RoleActivation,
        instruction: str,
        reference_refs: Mapping[str, ArtifactRef],
        workspace_override: Mapping[str, Any] | None = None,
        prepare_workspace: bool = True,
    ) -> tuple[dict[str, Any], ArtifactRef, ArtifactRef]:
        """Run one logical role while its aggregate ownership stays live.

        The aggregate lease belongs to the durable logical coroutine and is
        therefore renewed while it waits for native-process capacity.  The
        attempt lease is deliberately created later, inside
        ``_run_profile_inner``, only after a process permit is available.
        """

        effect_key = str(effect.get("effect_key") or effect.get("effect_id") or "")
        if self.background is not None and effect_key:
            self.background.assert_not_retired(effect_key)
            existing = self.background.task(effect_key)
            if existing is not asyncio.current_task():
                if existing is not None and not existing.done():
                    raise DeferredEffectError("role effect already has an owned execution task")

                async def owned_profile() -> Mapping[str, Any]:
                    return {"profile_result": await self.run_profile(
                        effect=effect, snapshot=snapshot, invocation_id=invocation_id,
                        lease_resource=lease_resource, fencing_token=fencing_token,
                        profile=profile, activation=activation, instruction=instruction,
                        reference_refs=reference_refs, workspace_override=workspace_override,
                        prepare_workspace=prepare_workspace,
                    )}

                # Inline/direct entry uses the same exact effect-key registry.
                # Own just this role operation, never an unrelated outer task.
                owned = asyncio.create_task(owned_profile())
                self.background.track(effect_key, owned)
                result = await owned
                return result["profile_result"]
            self.background.bind_lease(effect_key, invocation_id, lease_resource, fencing_token)
        self.role_leases.bind_background_business_lease(
            effect, owner_id=invocation_id, resource_key=lease_resource, fencing_token=fencing_token,
        )
        self.repository.leases.renew_lease(
            lease_resource,
            invocation_id,
            fencing_token,
            ttl_seconds=120,
        )
        heartbeat = asyncio.create_task(
            self.role_leases.lease_heartbeat(
                lease_resource,
                invocation_id,
                fencing_token,
            )
        )
        submitted = False
        try:
            result = await self.run_profile_inner(
                effect=effect,
                snapshot=snapshot,
                invocation_id=invocation_id,
                lease_resource=lease_resource,
                fencing_token=fencing_token,
                profile=profile,
                activation=activation,
                instruction=instruction,
                reference_refs=reference_refs,
                workspace_override=workspace_override,
                prepare_workspace=prepare_workspace,
            )
            submitted = True
            return result
        finally:
            heartbeat.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await heartbeat
            await self.supervisor.release_process_slot(reserve_successor=submitted and self.supervisor.capacity_pool is not None)

    async def run_profile_inner(
        self,
        *,
        effect: Mapping[str, Any],
        snapshot: AggregateSnapshot,
        invocation_id: str,
        lease_resource: str,
        fencing_token: int,
        profile: str,
        activation: RoleActivation,
        instruction: str,
        reference_refs: Mapping[str, ArtifactRef],
        workspace_override: Mapping[str, Any] | None = None,
        prepare_workspace: bool = True,
    ) -> tuple[dict[str, Any], ArtifactRef, ArtifactRef]:
        workflow_id = str(snapshot.workflow_id or (snapshot.aggregate_id if snapshot.aggregate_type == AggregateType.WORKFLOW else "") or "")
        workflow = self.repository.snapshots.read_snapshot(AggregateType.WORKFLOW, workflow_id) if workflow_id else None
        research_mode = str(
            (workflow.payload.get("research_mode") if workflow is not None else None)
            or snapshot.payload.get("research_mode")
            or "local_only"
        )
        command = RoleAttemptRequest(
            effect=effect, snapshot=snapshot, invocation_id=invocation_id, lease_resource=lease_resource,
            fencing_token=fencing_token, profile=profile, activation=activation, instruction=instruction,
            reference_refs=reference_refs, workspace_override=workspace_override, prepare_workspace=prepare_workspace,
            research_mode=research_mode,
        )
        effect_key = str(effect.get("effect_key") or effect.get("effect_id") or "")
        if self.background is not None and effect_key:
            self.background.assert_not_retired(effect_key)
        business_lease = semantic_business_lease(
            snapshot, owner_id=invocation_id, resource_key=lease_resource, fencing_token=fencing_token,
        )
        if business_lease:
            self.repository.role_assignments.assert_semantic_admission(
                workflow_id=snapshot.workflow_id, aggregate_type=snapshot.aggregate_type.value,
                aggregate_id=snapshot.aggregate_id, business_lease=business_lease,
                require_running=False,
            )
        assignment = self.existing_assignment(effect, snapshot, activation)
        if assignment is not None and assignment["state"] in {
            RoleAssignmentState.RESULT_RECORDED.value, RoleAssignmentState.SETTLED.value,
        }:
            if assignment.get("session_id") != invocation_id:
                raise SubmissionInvariantError("durable role receipt belongs to a different session")
            return self.assignment_replay.recorded_result(command, assignment).result
        stage_workspace_preparation = await self.workspace_preparation.execute(command)
        stage_verifier_context = await self.verifier_context.execute(command, stage_workspace_preparation)
        stage_reference_binding = await self.reference_binding.execute(command, stage_workspace_preparation)
        stage_prompt_construction = await self.prompt_construction.execute(command, stage_reference_binding, stage_verifier_context, stage_workspace_preparation)
        stage_playbook_binding = await self.playbook_binding.execute(command, stage_prompt_construction, stage_workspace_preparation)
        stage_tool_policy = await self.tool_policy.execute(command, stage_playbook_binding, stage_prompt_construction, stage_workspace_preparation)
        stage_assignment_reuse = await self.assignment_reuse.execute(command, stage_reference_binding, stage_tool_policy, stage_workspace_preparation)
        if isinstance(stage_assignment_reuse, AttemptReplay):
            return stage_assignment_reuse.result
        stage_role_session = await self.role_session.execute(command, stage_assignment_reuse, stage_prompt_construction, stage_reference_binding, stage_workspace_preparation)
        stage_harness_binding = await self.harness_binding.execute(command, stage_assignment_reuse, stage_role_session, stage_workspace_preparation)
        stage_assignment_replay = await self.assignment_replay.execute(command, stage_harness_binding, stage_role_session, stage_workspace_preparation)
        if isinstance(stage_assignment_replay, AttemptReplay):
            return stage_assignment_replay.result
        stage_attempt_admission = await self.attempt_admission.execute(command, stage_harness_binding, stage_role_session, stage_workspace_preparation)
        stage_attempt_pack = await self.attempt_pack.execute(
            command, stage_assignment_replay, stage_attempt_admission, stage_harness_binding, stage_role_session,
            stage_workspace_preparation,
        )
        stage_attempt_publication = await self.attempt_publication.execute(
            command, stage_attempt_admission, stage_attempt_pack, stage_harness_binding, stage_role_session,
            stage_workspace_preparation,
        )
        stage_worker_execution = await self.worker_execution.execute(command, stage_attempt_admission, stage_attempt_publication, stage_workspace_preparation)
        stage_process_result = await self.process_result.execute(
            command, stage_attempt_admission, stage_attempt_pack, stage_attempt_publication, stage_harness_binding,
            stage_role_session, stage_worker_execution,
        )
        stage_terminal_validation = await self.terminal_validation.execute(
            command, stage_attempt_admission, stage_attempt_pack, stage_harness_binding, stage_process_result,
            stage_role_session,
        )
        stage_attempt_completion = await self.attempt_completion.execute(
            command, stage_attempt_admission, stage_attempt_pack, stage_attempt_publication, stage_harness_binding,
            stage_process_result, stage_terminal_validation, stage_worker_execution,
        )
        return stage_attempt_completion
