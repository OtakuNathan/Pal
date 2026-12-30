from __future__ import annotations
from pal.bunshin.role_reads import SkillView
from pal.bunshin.profiles import SKILL_REVIEW_CAPABILITIES
from dataclasses import dataclass, replace
from pal.bunshin.storage.role_assignments import semantic_business_lease
from pathlib import Path
from pal.bunshin.artifacts import ContentAddressedArtifactStore
from pal.bunshin.paths import invocation_root
from pal.bunshin.repository import BunshinRepository
from pal.bunshin.submission_drafts import AUTHORING_CONTRACT_VERSION
from pal.bunshin.semantic_orchestration.role_environment import _bind_role_attempt_sandbox
import json
from pal.bunshin.harnesses import NATIVE_ROLE_HARNESS_ID
from pal.bunshin.ipc import BUNSHIN_RUNTIME_DB_PATH_ENV, python_subprocess_env
from pal.bunshin.native_role_attempt import NativeRoleAttempt
from pal.bunshin.role_root import issue_role_model
from pal.native_launch import installed_language_location
from pal.bunshin.sandbox import build_sandboxed_runner_invocation
from pal.bunshin.ipc import ROLE_GATEWAY_TOKEN_ENV
from pal.foundation.bwrap_permissions import ReadOnlyBind
from pal.bunshin.semantic_orchestration.attempt_models import (
    BoundRoleHarness, ClaimedRoleAttempt, MaterializedRolePack, PreparedRoleSession, PreparedRoleWorkspace,
    PublishedRoleAttempt, RoleAttemptRequest,
)


@dataclass
class AttemptPublication:
    artifacts: ContentAddressedArtifactStore
    repository: BunshinRepository
    runtime_db_path: Path | None
    runtime_root: Path
    runtime_mounts: tuple[ReadOnlyBind, ...] = ()
    skill_view: SkillView | None = None

    async def execute(
        self, command: RoleAttemptRequest, stage_attempt_admission: ClaimedRoleAttempt,
        stage_attempt_pack: MaterializedRolePack, stage_harness_binding: BoundRoleHarness,
        stage_role_session: PreparedRoleSession, stage_workspace_preparation: PreparedRoleWorkspace,
    ) -> PublishedRoleAttempt:
        assignment = stage_role_session.assignment
        assignment_lease = stage_attempt_admission.assignment_lease
        assignment_lease_resource = stage_attempt_admission.assignment_lease_resource
        attempt = stage_attempt_admission.attempt
        binding_ref = stage_workspace_preparation.binding_ref
        bound_reference_refs = stage_workspace_preparation.bound_reference_refs
        durable_prompt_reused = stage_harness_binding.durable_prompt_reused
        effective_harness_generation = stage_harness_binding.effective_harness_generation
        fencing_token = command.fencing_token
        harness_spec = stage_harness_binding.harness_spec
        invocation_id = command.invocation_id
        lease_resource = command.lease_resource
        mode = stage_workspace_preparation.mode
        pack = stage_attempt_pack.pack
        profile = command.profile
        role = stage_workspace_preparation.role
        run_id = stage_workspace_preparation.run_id
        snapshot = command.snapshot
        pack = _bind_role_attempt_sandbox(
            self.runtime_root,
            pack,
            run_id=run_id,
            durable_prompt_reused=durable_prompt_reused,
        )
        if pack.profile_group == "general" and pack.profile_name == "skill_curator":
            pack = replace(pack, metadata={**pack.metadata, "skill_review": True, "max_output_tokens": 16384},
                           allowed_capabilities=[name for name in pack.allowed_capabilities if name in SKILL_REVIEW_CAPABILITIES],
                           allowed_skills=[], memory_pack={})
        prompt_ref = self.artifacts.put_json(
            pack.to_dict(),
            artifact_type="RolePromptPackArtifact",
            child_refs=tuple(
                (ref.sha256, name)
                for name, ref in bound_reference_refs.items()
                if ref.artifact_type != "LocalPathReference"
            ),
        )
        self.repository.role_attempts.start_role_attempt(
            assignment_id=str(assignment["assignment_id"]),
            attempt_id_value=str(attempt["attempt_id"]),
            lease_resource_key=assignment_lease_resource,
            fencing_token=assignment_lease.fencing_token,
            prompt_pack_ref=prompt_ref.to_dict(),
            business_lease=semantic_business_lease(
                snapshot, owner_id=invocation_id, resource_key=lease_resource, fencing_token=fencing_token,
            ) or None,
        )
        assignment_access_token = self.repository.role_access.issue_role_attempt_access_token(
            assignment_id=str(assignment["assignment_id"]),
            attempt_id_value=str(attempt["attempt_id"]),
            fencing_token=assignment_lease.fencing_token,
        )
        self.repository.role_invocations.record_role_invocation(
            invocation_id=invocation_id,
            workflow_id=snapshot.workflow_id,
            aggregate_type=snapshot.aggregate_type,
            aggregate_id=snapshot.aggregate_id,
            lease_resource_key=lease_resource,
            fencing_token=fencing_token,
            role=role,
            mode=mode,
            role_profile_id=profile,
            harness_id=harness_spec.harness_id,
            harness_generation=effective_harness_generation,
            family_binding_sha=str(binding_ref.get("sha256") or ""),
            authoring_contract_version=AUTHORING_CONTRACT_VERSION,
            prompt_pack_ref=prompt_ref.to_dict(),
        )
        invocation_dir = invocation_root(self.runtime_root) / invocation_id
        invocation_dir.mkdir(parents=True, exist_ok=True)
        # The process pack belongs to the assignment lease, not the caller's
        # stale logical-effect fence.  Keep this path identical to the
        # attempt-local workspace paths above.
        attempt_dir = (
            invocation_dir
            / "attempts"
            / f"fence-{assignment_lease.fencing_token}"
        )
        attempt_dir.mkdir(parents=True, exist_ok=True)
        pack_path = attempt_dir / "pack.json"
        pack_path.write_text(json.dumps(pack.to_dict(), ensure_ascii=False, sort_keys=True), encoding="utf-8")
        if harness_spec.harness_id != NATIVE_ROLE_HARNESS_ID:
            raise ValueError(f"unsupported Bunshin role harness: {harness_spec.harness_id!r}")
        # Every role attempt runs as a `pal-native` child process on a private root the Manager built.
        modules = tuple(harness_spec.config.get("tool_providers") or ())
        if pack.metadata.get("skill_review"):
            modules = ("pal.execution.native_tools", "pal.bunshin.native_tools")
        skills = None
        if self.skill_view and "pal.plugins_builtin.skill.native_tools" in modules:
            skills = await self.skill_view()
        native = NativeRoleAttempt.start(
            runtime_root=self.runtime_root, invocation_id=invocation_id, run_id=run_id, pack=pack,
            model=issue_role_model(self.runtime_root, pack.metadata),
            native_binary=Path(harness_spec.worker_argv[0]),
            manager_database=self.runtime_db_path if self.runtime_db_path is not None else self.runtime_root / "pal.sqlite3",
            python=Path(installed_language_location()[0]),
            language_paths=(Path(installed_language_location()[1]),),
            tool_providers=modules, role_skills=skills,
            role_gateway_token=assignment_access_token,
        )
        argv, env = list(native.argv), dict(native.env)
        return PublishedRoleAttempt(argv=argv, env=env, pack=pack, prompt_ref=prompt_ref, native=native)
