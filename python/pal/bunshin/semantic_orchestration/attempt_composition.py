from __future__ import annotations
from pal.bunshin.semantic_orchestration.runtime_settings import RoleRuntimeSettings
from pal.bunshin.semantic_orchestration.workflow_requests import WorkflowRequests
from pathlib import Path
from pal.bunshin.artifacts import ContentAddressedArtifactStore
from pal.bunshin.repository import BunshinRepository
from pal.bunshin.semantic_orchestration.attempt_inputs import AttemptInputs
from pal.bunshin.semantic_orchestration.workflow_facts import WorkflowFacts
from pal.bunshin.task_ledger import TaskLedgerService
from pal.bunshin.background_assignments import BackgroundAssignments
from pal.bunshin.semantic_orchestration.assignment_identity import AssignmentIdentity
from pal.bunshin.semantic_orchestration.assignment_retries import AssignmentRetries
from pal.bunshin.semantic_orchestration.role_checkpoints import RoleCheckpoints
from pal.bunshin.role_runtime import RoleSupervisor
from pal.bunshin.semantic_orchestration.callbacks import WorkerEventPublisher
from pal.bunshin.semantic_orchestration.callbacks import BrokerRunRegistrar
from pal.bunshin.semantic_orchestration.callbacks import BrokerRunUnregistrar
from pal.bunshin.workspace_resources import WorkspaceLockRegistry
from pal.bunshin.worker_processes import WorkerProcesses
from pal.bunshin.semantic_orchestration.role_leases import RoleLeases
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
from pal.bunshin.semantic_orchestration.attempt_execution import AttemptExecution
from pal.foundation.bwrap_permissions import ReadOnlyBind
from pal.lsp.ipc import lsp_runtime_dir


def build_attempt_execution(
    assignment_identity: AssignmentIdentity,
    assignment_retries: AssignmentRetries,
    attempt_inputs: AttemptInputs,
    role_checkpoints: RoleCheckpoints,
    role_leases: RoleLeases,
    workflow_facts: WorkflowFacts,
    artifacts: ContentAddressedArtifactStore,
    background: BackgroundAssignments,
    processes: WorkerProcesses,
    settings: RoleRuntimeSettings,
    publish_worker_event: WorkerEventPublisher | None,
    register_broker_run: BrokerRunRegistrar | None,
    repository: BunshinRepository,
    requests: WorkflowRequests,
    runtime_db_path: Path | None,
    runtime_root: Path,
    supervisor: RoleSupervisor,
    task_ledger: TaskLedgerService,
    unregister_broker_run: BrokerRunUnregistrar | None,
    workspace_locks: WorkspaceLockRegistry,
) -> AttemptExecution:
    lsp_directory = lsp_runtime_dir(runtime_root.expanduser().absolute())
    return AttemptExecution(
        workspace_preparation=WorkspacePreparation(
            artifacts=artifacts, attempt_inputs=attempt_inputs,
            repository=repository, requests=requests, runtime_root=runtime_root,
            assignment_retries=assignment_retries, role_checkpoints=role_checkpoints,
        ),
        verifier_context=VerifierContext(artifacts=artifacts),
        reference_binding=ReferenceBinding(repository=repository, task_ledger=task_ledger, workflow_facts=workflow_facts),
        prompt_construction=PromptConstruction(workflow_facts=workflow_facts),
        playbook_binding=PlaybookBinding(artifacts=artifacts),
        tool_policy=ToolPolicy(artifacts=artifacts, repository=repository, runtime_root=runtime_root),
        assignment_reuse=AssignmentReuse(
            artifacts=artifacts, assignment_identity=assignment_identity, assignment_retries=assignment_retries,
            background=background, repository=repository, role_checkpoints=role_checkpoints,
        ),
        role_session=RoleSession(assignment_retries=assignment_retries, repository=repository, background=background),
        harness_binding=HarnessBinding(artifacts=artifacts, repository=repository, role_checkpoints=role_checkpoints),
        assignment_replay=AssignmentReplay(artifacts=artifacts, background=background, role_checkpoints=role_checkpoints),
        attempt_admission=AttemptAdmission(repository=repository, supervisor=supervisor),
        attempt_pack=AttemptPack(settings=settings, role_checkpoints=role_checkpoints, runtime_root=runtime_root),
        attempt_publication=AttemptPublication(
            skill_view=settings.skill_view, artifacts=artifacts, repository=repository, runtime_db_path=runtime_db_path, runtime_root=runtime_root,
            runtime_mounts=(ReadOnlyBind(lsp_directory, lsp_directory, required=False),),
        ),
        worker_execution=WorkerExecution(
            processes=processes, publish_worker_event=publish_worker_event, register_broker_run=register_broker_run,
            repository=repository, role_leases=role_leases, supervisor=supervisor,
            unregister_broker_run=unregister_broker_run, workspace_locks=workspace_locks,
        ),
        process_result=ProcessResult(repository=repository, role_checkpoints=role_checkpoints),
        terminal_validation=TerminalValidation(repository=repository, role_checkpoints=role_checkpoints),
        attempt_completion=AttemptCompletion(artifacts=artifacts, repository=repository, role_checkpoints=role_checkpoints),
        repository=repository,
        role_leases=role_leases,
        supervisor=supervisor,
        background=background,
    )
