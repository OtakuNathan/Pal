from __future__ import annotations
from dataclasses import dataclass
from pal.bunshin.artifacts import ContentAddressedArtifactStore
from pal.bunshin.repository import BunshinRepository
from pal.shared import BunshinInvocationPack
from pal.bunshin.semantic_orchestration.role_checkpoints import RoleCheckpoints
from pal.bunshin.role_protocol import RoleAssignmentState
from pal.bunshin.semantic_orchestration.assignment_rules import _assignment_input_fingerprint
from pal.bunshin.semantic_orchestration.role_environment import (
    _reconcile_declared_input_reference_binds, _refresh_ephemeral_role_reference_binds,
    _refresh_verified_workspace_inputs,
)
from pal.bunshin.sandbox import _workspace_path_from_pack
from pal.bunshin.harnesses import NATIVE_ROLE_HARNESS_ID, PAL_HARNESS_ID, native_role_harness_spec, pal_harness_spec
from pal.bunshin.contracts import SubmissionInvariantError
from pal.bunshin.semantic_orchestration.attempt_models import AssignmentReuse, BoundRoleHarness, PreparedRoleSession, PreparedRoleWorkspace, RoleAttemptRequest


@dataclass
class HarnessBinding:
    artifacts: ContentAddressedArtifactStore
    repository: BunshinRepository
    role_checkpoints: RoleCheckpoints

    async def execute(
        self, command: RoleAttemptRequest, stage_assignment_reuse: AssignmentReuse,
        stage_role_session: PreparedRoleSession, stage_workspace_preparation: PreparedRoleWorkspace,
    ) -> BoundRoleHarness:
        assignment = stage_role_session.assignment
        durable_prompt_reused = stage_role_session.durable_prompt_reused
        harness_generation = stage_workspace_preparation.harness_generation
        invocation_id = command.invocation_id
        pack = stage_assignment_reuse.pack
        role = stage_workspace_preparation.role
        role_session = stage_role_session.role_session
        input_fingerprint = _assignment_input_fingerprint(assignment)
        harness_spec = harness_generation.select(role)
        # A tuple, not a set: a spec's config is a mapping, and does not hash.
        if harness_spec not in (pal_harness_spec(), native_role_harness_spec()):
            raise ValueError("Bunshin role execution requires a built-in Pal harness")
        # A historical Pal session keeps the generation used to encrypt its
        # checkpoint even when the installed Python or worker module moved.
        session_harness_id = str(
            role_session.get("preferred_harness_id") or ""
        ).strip()
        if (session_harness_id not in {"", PAL_HARNESS_ID, NATIVE_ROLE_HARNESS_ID}
                and assignment["state"] not in {RoleAssignmentState.RESULT_RECORDED.value, RoleAssignmentState.SETTLED.value}):
            raise SubmissionInvariantError("historical external harness session requires reconciliation before Pal can run")
        session_harness_generation = str(
            role_session.get("preferred_harness_generation") or ""
        ).strip()
        completed_harness_attempt = (
            self.repository.role_attempts.read_latest_completed_role_harness_attempt(
                session_id=invocation_id,
                harness_id=harness_spec.harness_id,
            )
        )
        completed_harness_generation = str(
            (completed_harness_attempt or {}).get("harness_generation") or ""
        ).strip()
        if completed_harness_generation:
            effective_harness_generation = completed_harness_generation
        elif (
            session_harness_id == harness_spec.harness_id
            and session_harness_generation
        ):
            effective_harness_generation = session_harness_generation
        else:
            effective_harness_generation = harness_generation.generation_hash
        if assignment["state"] in {
            RoleAssignmentState.QUEUED.value,
            RoleAssignmentState.RETRY_QUEUED.value,
        }:
            original_prompt_ref = self.role_checkpoints.retry_assignment_prompt_ref(
                assignment, harness_id=harness_spec.harness_id,
            )
            if original_prompt_ref != stage_workspace_preparation.retry_prompt_ref:
                raise SubmissionInvariantError("role retry prompt changed after workspace preparation")
            if original_prompt_ref is not None:
                durable_pack = BunshinInvocationPack.from_dict(
                    dict(self.artifacts.read_json(original_prompt_ref))
                )
                if _workspace_path_from_pack(durable_pack) != _workspace_path_from_pack(pack):
                    raise SubmissionInvariantError("role retry selected a workspace that was not prepared")
                durable_pack = _reconcile_declared_input_reference_binds(
                    durable_pack, pack, request=stage_workspace_preparation.request,
                )
                durable_pack = _refresh_ephemeral_role_reference_binds(durable_pack, pack)
                pack = _refresh_verified_workspace_inputs(
                    durable_pack, pack, bound_entries=stage_workspace_preparation.bound_input_entries,
                    manager_input_names=tuple((assignment.get("input_refs") or {}).keys()),
                )
                durable_prompt_reused = True
        return BoundRoleHarness(
            durable_prompt_reused=durable_prompt_reused, effective_harness_generation=effective_harness_generation,
            harness_spec=harness_spec, input_fingerprint=input_fingerprint, pack=pack,
            pal_checkpoint_capable=(harness_spec.harness_id == PAL_HARNESS_ID),
        )
