"""End-to-end work protocol for a native Bunshin role: authoring, submission receipt, and pipeline completion."""
from __future__ import annotations

import asyncio
import contextlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import tempfile
from types import SimpleNamespace
from typing import Any
from unittest.mock import MagicMock

import pytest

from pal.bunshin.config import bunshin_db_path
from pal.bunshin.contracts import ActionEnvelope, AggregateType, SubmissionInvariantError
from pal.bunshin.harnesses import NATIVE_ROLE_HARNESS_ID, native_role_harness_spec
from pal.bunshin.ipc import ROLE_GATEWAY_TOKEN_ENV, start_role_gateway_server
from pal.bunshin.native_role_attempt import NativeRoleAttempt
from pal.bunshin.native_tools import ROLE_PACK_FILENAME, register_native_tools, write_role_pack
from pal.bunshin.role_gateway import RoleAssignmentGateway
from pal.bunshin.role_protocol import RoleAssignmentRequest, RoleAssignmentState
from pal.bunshin.role_root import issue_role_model
from pal.bunshin.sandbox import PAL_BUNSHIN_RUNTIME_ROOT_ENV
from pal.bunshin.semantic_orchestration.attempt_completion import AttemptCompletion
from pal.bunshin.semantic_orchestration.attempt_harness_binding import HarnessBinding
from pal.bunshin.semantic_orchestration.attempt_process_result import ProcessResult
from pal.bunshin.semantic_orchestration.attempt_terminal_validation import TerminalValidation
from pal.bunshin.semantic_orchestration.attempt_worker_execution import WorkerExecution
from pal.bunshin.semantic_orchestration.role_checkpoints import RoleCheckpoints
from pal.bunshin.service import BunshinWorkflowService
from pal.bunshin.submission_drafts import AUTHORING_CONTRACT_VERSION
from pal.bunshin.worker_processes import WorkerProcesses
from pal.bunshin.workspace_resources import WorkspaceLockRegistry
from pal.foundation import PalV2Database
from pal.foundation.sidecar import dispatch_sidecar_request, pack_sidecar_message, read_sidecar_message
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef
from pal.shared import BunshinInvocationPack
from pal.skill.models import SkillModel
from tests.isolated_demo.developer.test_native_active_tools import _start_model_server, _text_reply, _tool_calls_reply
from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION, _build


def _role_launch() -> dict[str, Any]:
    from pal.native_launch import installed_language_location

    python, package = installed_language_location()
    spec = native_role_harness_spec(executable=_build() / "pal-native")
    return {
        "native_binary": Path(spec.worker_argv[0]),
        "python": Path(python),
        "language_paths": (Path(package),),
        "tool_providers": tuple(spec.config["tool_providers"]),
    }


def test_installed_role_mounts_only_the_binary_and_private_libraries(tmp_path):
    from pal.bunshin.sandbox import NativeRoleSandbox, _bind_installed_language

    prefix = tmp_path / "venv"
    binary = prefix / "bin/pal-native"
    binary.parent.mkdir(parents=True)
    binary.touch()
    python = binary.with_name("python")
    python.symlink_to("/usr/bin/python3")
    libraries = prefix / "lib/pal-native"
    packages = prefix / "lib/python/site-packages"
    packages.mkdir(parents=True)
    root = tmp_path / "role"
    root.mkdir()
    role = NativeRoleSandbox(root, binary, python, (packages,))
    with pytest.raises(RuntimeError, match="invalid native role installation"):
        _bind_installed_language([], role)
    libraries.symlink_to(tmp_path, target_is_directory=True)
    with pytest.raises(RuntimeError, match="invalid native role installation"):
        _bind_installed_language([], role)
    libraries.unlink()
    libraries.mkdir()
    args = []
    _bind_installed_language(args, role)
    readonly = [Path(args[i + 1]) for i, flag in enumerate(args) if flag == "--ro-bind"]
    assert readonly == [binary, libraries, python, packages]


def test_installed_role_protocol_uses_release_prefix(tmp_path):
    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("private installed native release prefix not supplied")
    prefix = Path(prefix).resolve()
    env = {key: os.environ[key] for key in ("PATH", "LANG", "LC_ALL", "TZ") if key in os.environ}
    env.update(HOME=str(tmp_path), NO_PROXY="127.0.0.1,localhost", PAL_NATIVE_MODEL_BUILD=str(prefix / "bin"))
    script = """
import sys
from pathlib import Path
import pal
from pal.bunshin.harnesses import native_role_harness_spec

prefix = Path(sys.prefix)
assert Path(pal.__file__).is_relative_to(prefix)
assert Path(native_role_harness_spec().worker_argv[0]) == prefix / "bin/pal-native"
# Only the test fixtures come from the checkout. The Manager and the
# sandboxed resident must agree on the installed package location.
sys.path.extend(sys.argv[1:])
from tests import test_native_bunshin_role_protocol as cases
assert cases._role_launch()["language_paths"] == (Path(pal.__file__).parents[1],)
cases.test_native_role_submits_through_role_gateway_and_completes_pipeline()
cases.test_native_role_without_submission_receipt_is_rejected_by_terminal_validation()
"""
    subprocess.run([prefix / "bin/python", "-I", "-c", script, str(Path(__file__).resolve().parents[1]),
                    str(Path(pytest.__file__).resolve().parents[1])],
                   cwd=tmp_path, env=env, timeout=90, check=True)


def _setup_manager_runtime(
    manager: Path,
    *,
    upstream_url: str,
) -> tuple[PalV2Database, BunshinWorkflowService, RoleAssignmentGateway, Path, dict[str, Any]]:
    """Build a short-path Manager root with DB, endpoint secret, git workspace, and claimed assignment."""
    database = PalV2Database(manager / "pal.sqlite3")
    database.initialize((LLMEndpointModel, PalRuntimeSettingModel, SkillModel))
    LLMEndpointRepository().upsert(
        provider="openai",
        model_id="coder",
        wire_shape="openai_completion",
        base_url=upstream_url,
        auth_kind="api_key_ref",
        credential_ref="FIXTURE_KEY",
        thinking_levels_blob=["off"],
        default_thinking_level="off",
        capabilities_blob=DECLARATION,
    )
    RuntimeSettingRepository().set_active_llm_endpoint_id("openai-coder")
    EncryptedFileSecretStore(manager / "secrets.json").set_secret(
        SecretRef("FIXTURE_KEY"), "sk-native-role-protocol-secret",
    )

    service = BunshinWorkflowService(manager)
    gateway = RoleAssignmentGateway(service)

    workspace = manager / "ws"
    workspace.mkdir()
    subprocess.run(["git", "init", "-b", "main"], cwd=workspace, capture_output=True, text=True, check=True)
    subprocess.run(["git", "config", "user.email", "test@example.com"], cwd=workspace, capture_output=True, text=True, check=True)
    subprocess.run(["git", "config", "user.name", "Test"], cwd=workspace, capture_output=True, text=True, check=True)
    (workspace / "README.md").write_text("gateway\n", encoding="utf-8")
    (workspace / "src" / "router").mkdir(parents=True)
    (workspace / "src" / "router" / "router.py").write_text("VALUE = 1\n", encoding="utf-8")
    subprocess.run(["git", "add", "."], cwd=workspace, capture_output=True, text=True, check=True)
    subprocess.run(["git", "commit", "-m", "initial"], cwd=workspace, capture_output=True, text=True, check=True)
    # A real workspace edit for the candidate submission to detect via git_shim -> role-gateway.sock.
    (workspace / "src" / "router" / "router.py").write_text("VALUE = 2\n", encoding="utf-8")

    work_view_payload = {
        "module_name": "router",
        "execution_adapter": "software_module",
        "contract": "route deterministically",
        "implementation_scopes": [{"kind": "directory", "path": "src/router"}],
        "contract_paths": ["include/router.hpp"],
        "write_path_scopes": [{"kind": "directory", "path": "src/router"}],
        "dependency_contracts": {},
    }
    work_view_file = manager / "module_work_view.json"
    work_view_file.write_text(json.dumps(work_view_payload, ensure_ascii=False, sort_keys=True), encoding="utf-8")
    input_ref = service.artifacts.put_json(work_view_payload, artifact_type="ModuleWorkViewArtifact")
    run_dir = manager / "run_dir"
    artifact_dir = run_dir / "artifacts"
    artifact_dir.mkdir(parents=True)
    service.repository.transitions.dispatch(
        ActionEnvelope(
            action_type="CREATE_WORKFLOW",
            workflow_id="wf-1",
            aggregate_type=AggregateType.WORKFLOW,
            aggregate_id="wf-1",
            actor="test",
            expected_version=0,
        )
    )
    service.repository.transitions.dispatch(
        ActionEnvelope(
            action_type="CREATE_NODE_RUN",
            workflow_id="wf-1",
            aggregate_type=AggregateType.DAG_NODE_RUN,
            aggregate_id="node-1",
            actor="test",
            expected_version=0,
            payload={
                "epoch_id": "epoch-1",
                "module_name": "router",
                "unit_contract_ref": {"sha256": "contract-router"},
            },
        )
    )
    service.repository.role_sessions.ensure_role_session(
        session_id="sess-1",
        workflow_id="wf-1",
        aggregate_type=AggregateType.DAG_NODE_RUN,
        aggregate_id="node-1",
        role="implementation",
        mode="produce",
        role_profile_id="software_engineering.v2_coder",
        family_binding_sha="binding",
        scope_kind="module",
        subject_key="router",
    )
    assignment = service.repository.role_assignments.create_role_assignment(
        RoleAssignmentRequest(
            assignment_key="router-cycle-1",
            session_id="sess-1",
            workflow_id="wf-1",
            aggregate_type=AggregateType.DAG_NODE_RUN.value,
            aggregate_id="node-1",
            role="implementation",
            mode="produce",
            role_profile_id="software_engineering.v2_coder",
            family_binding_sha="binding",
            input_fingerprint="router-input",
            required_inputs=(),
            input_refs={"module_work_view": input_ref.to_dict()},
            execution_spec={"effect_type": "run_implementation_role"},
            submission_kind="candidate",
        )
    )
    assignment_id = str(assignment["assignment_id"])
    attempt = service.repository.role_assignments.claim_role_assignment(assignment_id)
    attempt_id = str(attempt["attempt_id"])
    lease_resource = f"assignment:{assignment_id}"
    lease = service.repository.leases.claim_lease(
        lease_resource,
        attempt_id,
        ttl_seconds=120,
    )
    invocation_lease_resource = "node:node-1"
    invocation_lease = service.repository.leases.claim_lease(
        invocation_lease_resource,
        "sess-1",
        ttl_seconds=120,
    )
    pack = BunshinInvocationPack(
        invocation_id="sess-1",
        goal="implement router",
        instruction="Update the checklist and submit the candidate.",
        profile_group="software_engineering",
        profile_name="v2_coder",
        bunshin_profile="software_engineering.v2_coder",
        allowed_capabilities=[
            "op_bunshin_update_checklist",
            "op_bunshin_candidate_submit",
        ],
        workspace={
            "repo_path": str(workspace),
            "run_dir": str(run_dir),
            "artifact_dir": str(artifact_dir),
            "reference_paths": [
                {"name": "module_work_view", "path": "/pal/references/module_work_view.json", "bound_input": True},
            ],
            "output_policy": {
                "primary_artifact": "coder_report.json",
                "allowed_output_types": ["ModuleCoderReport", "ModuleSplitRequest"],
            },
            "bunshin": {
                "workflow_id": "wf-1",
                "invocation_id": attempt_id,
                "lease_resource_key": lease_resource,
                "fencing_token": lease.fencing_token,
                "role": "implementation",
                "mode": "produce",
                "authoring_input_fingerprint": "router-input",
                "authoring_contract_version": AUTHORING_CONTRACT_VERSION,
            },
        },
        metadata={
            "sandbox": {"enabled": True, "backend": "bwrap", "run_id": "run-1", "workspace_path": str(workspace)},
            "requirements_brief": {
                "references": [{"name": "module_work_view", "path": str(work_view_file)}],
            },
            "bunshin": {
                "workflow_id": "wf-1",
                "role": "implementation",
                "mode": "produce",
            },
            "llm_endpoint_id": "openai-coder",
        },
    )
    prompt_ref = service.artifacts.put_json(pack.to_dict(), artifact_type="RolePromptPackArtifact")
    service.repository.role_invocations.record_role_invocation(
        invocation_id="sess-1",
        workflow_id="wf-1",
        aggregate_type=AggregateType.DAG_NODE_RUN,
        aggregate_id="node-1",
        lease_resource_key=invocation_lease_resource,
        fencing_token=invocation_lease.fencing_token,
        role="implementation",
        mode="produce",
        role_profile_id="software_engineering.v2_coder",
        harness_id=NATIVE_ROLE_HARNESS_ID,
        harness_generation="gen-1",
        family_binding_sha="binding",
        authoring_contract_version=AUTHORING_CONTRACT_VERSION,
        prompt_pack_ref=prompt_ref.to_dict(),
    )
    service.repository.role_attempts.start_role_attempt(
        assignment_id=assignment_id,
        attempt_id_value=attempt_id,
        lease_resource_key=lease_resource,
        fencing_token=lease.fencing_token,
        prompt_pack_ref=prompt_ref.to_dict(),
    )
    access_token = service.repository.role_access.issue_role_attempt_access_token(
        assignment_id=assignment_id,
        attempt_id_value=attempt_id,
        fencing_token=lease.fencing_token,
    )
    binding = {
        "assignment": service.repository.role_assignments.read_role_assignment(assignment_id),
        "attempt": attempt,
        "lease": lease,
        "lease_resource": lease_resource,
        "invocation_fencing_token": invocation_lease.fencing_token,
        "pack": pack,
        "prompt_ref": prompt_ref,
        "access_token": access_token,
    }
    return database, service, gateway, workspace, binding


async def _serve_gateway(runtime_root: Path, gateway: RoleAssignmentGateway):
    async def call_method(method: str, params: dict[str, Any]) -> dict[str, Any]:
        return gateway.call(method, dict(params or {}))

    async def handle_client(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        try:
            while not reader.at_eof():
                try:
                    request = await read_sidecar_message(reader)
                except asyncio.IncompleteReadError:
                    return
                writer.write(
                    pack_sidecar_message(
                        await dispatch_sidecar_request(
                            request,
                            call_method,
                        )
                    )
                )
                await writer.drain()
        except (ConnectionError, OSError, ValueError):
            return
        finally:
            writer.close()
            with contextlib.suppress(Exception):
                await writer.wait_closed()

    server, _info = await start_role_gateway_server(runtime_root, handle_client)
    return server


def test_bunshin_native_tools_refuse_missing_pack_and_validate_inputs(tmp_path: Path):
    """The provider fails loudly without role_pack.json, mounts only allowed workflow specs, and validates args."""
    with pytest.raises(ValueError, match=ROLE_PACK_FILENAME):
        register_native_tools(lambda *_args: None, tmp_path, lambda _policy: None)

    pack = BunshinInvocationPack(
        invocation_id="sess-1",
        goal="test",
        allowed_capabilities=[
            "op_bunshin_update_checklist",
            "op_bunshin_ask_question",
            "op_file_read",  # Not a workflow spec: ignored here.
        ],
        workspace={"bunshin": {"role": "implementation", "mode": "produce"}},
    )
    write_role_pack(tmp_path, pack, manager_runtime_root=tmp_path)
    registered: dict[str, tuple[Any, Any]] = {}
    register_native_tools(lambda desc, handler: registered.__setitem__(desc.alias, (desc, handler)), tmp_path, lambda _p: None)

    assert sorted(registered) == ["ask_question", "update_checklist"]
    assert registered["update_checklist"][0].mode == "direct"
    # Invalid args rejected cleanly by Pydantic validation.
    bad = registered["update_checklist"][1]({"plan": []}, {"call_id": "c1"})
    assert bad.ok is False and bad.status == "rejected"
    assert bad.structured and bad.structured["error_code"] == "invalid_arguments"
    # Unsupported host-bound workflow capability refused explicitly rather than silently dropped.
    unsupported = registered["ask_question"][1](
        {"title": "Confirm", "question": "Proceed?", "option_1": "yes", "option_2": "no", "option_3": "cancel"},
        {"call_id": "c2"},
    )
    assert unsupported.ok is False and unsupported.status == "rejected"
    assert unsupported.structured and unsupported.structured["error_code"] == "unsupported_role_capability"


def test_native_harness_persists_its_own_root_without_python_checkpoints(tmp_path: Path):
    """Native roles persist their own private root instead of emitting Python agent-session checkpoints."""
    from pal.bunshin.harnesses import single_harness_generation

    service = BunshinWorkflowService(tmp_path)
    checkpoints = RoleCheckpoints(artifacts=service.artifacts, inject_skill=None, repository=service.repository, runtime_root=tmp_path)
    binding = HarnessBinding(artifacts=service.artifacts, repository=service.repository, role_checkpoints=checkpoints)
    pack = BunshinInvocationPack(invocation_id="sess-1", goal="g")

    def run_for(spec):
        return asyncio.run(
            binding.execute(
                SimpleNamespace(invocation_id="sess-1"),
                SimpleNamespace(pack=pack),
                SimpleNamespace(
                    assignment={"state": "running", "input_fingerprint": "fp-1"},
                    durable_prompt_reused=False,
                    role_session={},
                ),
                SimpleNamespace(
                    harness_generation=single_harness_generation(spec),
                    role="implementation",
                    retry_prompt_ref=None,
                    request=None,
                    bound_input_entries=(),
                ),
            )
        )

    assert run_for(native_role_harness_spec()).pal_checkpoint_capable is False


def _make_worker_exec(repository: Any, processes: WorkerProcesses, published: list[dict[str, Any]] | None = None) -> WorkerExecution:
    @contextlib.asynccontextmanager
    async def process_shell(owner: Any, *, run_id: str):
        _ = run_id
        async with owner:
            yield

    async def beat(*_args: Any) -> None:
        await asyncio.sleep(3600)

    async def publish(event: dict[str, Any]) -> None:
        if published is not None:
            published.append(dict(event))

    return WorkerExecution(
        processes=processes,
        publish_worker_event=publish if published is not None else None,
        register_broker_run=None,
        repository=repository,
        role_leases=SimpleNamespace(lease_heartbeat=lambda *_args: beat()),
        supervisor=SimpleNamespace(process_shell=process_shell),
        unregister_broker_run=None,
        workspace_locks=WorkspaceLockRegistry(),
    )


def test_native_role_submits_through_role_gateway_and_completes_pipeline():
    """Real pal-native in bwrap calls update_checklist + submit_candidate over role-gateway.sock and passes
    WorkerExecution -> ProcessResult -> TerminalValidation -> AttemptCompletion."""
    manager = Path(tempfile.mkdtemp(prefix="nr-", dir="/tmp"))
    replies = [
        _tool_calls_reply(
            "r1",
            [("call_check_1", "update_checklist", {"plan": [{"step": "update router.py", "status": "completed"}]})],
        ),
        _tool_calls_reply(
            "r2",
            [("call_submit_1", "submit_candidate", {})],
        ),
        _text_reply("r3", "Candidate submitted cleanly."),
    ]
    requests: list[dict[str, Any]] = []

    def respond(payload: dict[str, Any]) -> dict[str, Any]:
        index = len(requests)
        requests.append(payload)
        return replies[index]

    server, upstream_url = _start_model_server(respond)
    database, service, gateway, _workspace, binding = _setup_manager_runtime(manager, upstream_url=upstream_url)
    try:
        async def scenario():
            gateway_server = await _serve_gateway(manager, gateway)
            async with gateway_server:
                serve_task = asyncio.create_task(gateway_server.serve_forever())
                try:
                    attempt = NativeRoleAttempt.start(
                        runtime_root=manager,
                        invocation_id="sess-1",
                        run_id="run-1",
                        pack=binding["pack"],
                        model=issue_role_model(manager, binding["pack"].metadata),
                        manager_database=manager / "pal.sqlite3",
                        **_role_launch(),
                        role_gateway_token=binding["access_token"],
                    )
                    processes = WorkerProcesses()
                    published: list[dict[str, Any]] = []
                    checkpoints = RoleCheckpoints(
                        artifacts=service.artifacts,
                        inject_skill=None,
                        repository=service.repository,
                        runtime_root=manager,
                    )
                    worker_exec = _make_worker_exec(service.repository, processes, published)
                    command = SimpleNamespace(
                        effect={"effect_key": "e1"},
                        invocation_id="sess-1",
                        fencing_token=binding["invocation_fencing_token"],
                        lease_resource="node:node-1",
                        snapshot=SimpleNamespace(workflow_id="wf-1", aggregate_type=AggregateType.DAG_NODE_RUN, aggregate_id="node-1"),
                    )
                    admission = SimpleNamespace(
                        assignment_lease=binding["lease"],
                        assignment_lease_resource=binding["lease_resource"],
                        attempt=binding["attempt"],
                    )
                    pack_stage = SimpleNamespace(continuation_output_path=manager / "unused-continuation.json")
                    harness_stage = SimpleNamespace(pal_checkpoint_capable=False)
                    session_stage = SimpleNamespace(assignment=binding["assignment"])
                    workspace_stage = SimpleNamespace(role="implementation", run_id="run-1")
                    publication = SimpleNamespace(
                        argv=list(attempt.argv),
                        env=dict(attempt.env),
                        pack=binding["pack"],
                        prompt_ref=binding["prompt_ref"],
                        native=attempt,
                    )

                    exited = await worker_exec.execute(command, admission, publication, workspace_stage)
                    collected = await ProcessResult(service.repository, checkpoints).execute(
                        command, admission, pack_stage, publication, harness_stage, session_stage, exited,
                    )
                    validated = await TerminalValidation(service.repository, checkpoints).execute(
                        command, admission, pack_stage, harness_stage, collected, session_stage,
                    )
                    completed = await AttemptCompletion(service.artifacts, service.repository, checkpoints).execute(
                        command, admission, pack_stage, publication, harness_stage, collected, validated, exited,
                    )
                    return exited, validated, completed, dict(attempt.env)
                finally:
                    serve_task.cancel()
                    with contextlib.suppress(asyncio.CancelledError):
                        await serve_task

        exited, validated, (terminal, prompt_ref, terminal_ref), attempt_env = asyncio.run(scenario())
        # The report the Manager compiled saw the worktree through the sandboxed git shim, which asked the gateway.
        submission = service.artifacts.read_json(validated.assignment_after_process["submission_artifact_ref"])
        assert submission["files_changed"] == ["src/router/router.py"], submission
        # Both drafts were authored through the gateway: the checklist recorded, and the candidate frozen at its receipt.
        with sqlite3.connect(bunshin_db_path(manager)) as connection:
            rows = sorted(connection.execute(
                "SELECT draft_kind, status, payload_json FROM bunshin_submission_drafts WHERE invocation_id = ?",
                (binding["attempt"]["attempt_id"],),
            ).fetchall())
        assert [(kind, status) for kind, status, _ in rows] == [("candidate", "submitted"), ("work_items", "active")], rows
        work_items_payload = json.loads(rows[1][2])
        assert any(
            item.get("summary") == "update router.py" and item.get("status") == "completed"
            for item in work_items_payload.get("items", [])
        ), work_items_payload
    finally:
        database.close()
        server.shutdown()
        server.server_close()
        shutil.rmtree(manager, ignore_errors=True)

    assert exited.worker_error == "" and exited.owner.returncode == 0
    assert len(requests) == 3
    for request in requests:
        names = {tool["function"]["name"] for tool in request.get("tools", ())}
        assert {"submit_candidate", "update_checklist"} <= names
        assert not names.intersection({"run_shell", "read_file", "write_file", "edit_file"})
    # The durable submission receipt was recorded by the Manager over role-gateway.sock before turn end.
    assert validated.assignment_after_process["state"] == RoleAssignmentState.RESULT_RECORDED.value
    assert validated.assignment_after_process["submission_artifact_ref"]["sha256"]
    assert validated.assignment_after_process["submission_payload_hash"]
    # AttemptCompletion turned the receipt into the terminal artifact without needing a Python checkpoint.
    assert terminal["payload"]["status"] == "completed"
    assert prompt_ref == binding["prompt_ref"]
    assert terminal_ref.sha256
    # What the sandboxed role was given: the gateway's token, and the Manager's root for the git shim to find it.
    assert attempt_env[ROLE_GATEWAY_TOKEN_ENV] == binding["access_token"]
    assert attempt_env[PAL_BUNSHIN_RUNTIME_ROOT_ENV] == str(manager.resolve())


def test_native_role_without_submission_receipt_is_rejected_by_terminal_validation():
    """Completing a turn without calling the role submission tool fails TerminalValidation with SubmissionInvariantError."""
    manager = Path(tempfile.mkdtemp(prefix="nr-", dir="/tmp"))
    requests: list[dict[str, Any]] = []

    def respond(payload: dict[str, Any]) -> dict[str, Any]:
        requests.append(payload)
        return _text_reply("r1", "All done without submitting!")

    server, upstream_url = _start_model_server(respond)
    database, service, gateway, _workspace, binding = _setup_manager_runtime(manager, upstream_url=upstream_url)
    try:
        async def scenario():
            gateway_server = await _serve_gateway(manager, gateway)
            async with gateway_server:
                serve_task = asyncio.create_task(gateway_server.serve_forever())
                try:
                    attempt = NativeRoleAttempt.start(
                        runtime_root=manager,
                        invocation_id="sess-1",
                        run_id="run-1",
                        pack=binding["pack"],
                        model=issue_role_model(manager, binding["pack"].metadata),
                        manager_database=manager / "pal.sqlite3",
                        **_role_launch(),
                        role_gateway_token=binding["access_token"],
                    )
                    checkpoints = RoleCheckpoints(
                        artifacts=service.artifacts,
                        inject_skill=None,
                        repository=service.repository,
                        runtime_root=manager,
                    )
                    worker_exec = _make_worker_exec(service.repository, WorkerProcesses())
                    command = SimpleNamespace(
                        effect={"effect_key": "e2"},
                        invocation_id="sess-1",
                        fencing_token=binding["invocation_fencing_token"],
                        lease_resource="node:node-1",
                        snapshot=SimpleNamespace(workflow_id="wf-1", aggregate_type=AggregateType.DAG_NODE_RUN, aggregate_id="node-1"),
                    )
                    admission = SimpleNamespace(
                        assignment_lease=binding["lease"],
                        assignment_lease_resource=binding["lease_resource"],
                        attempt=binding["attempt"],
                    )
                    pack_stage = SimpleNamespace(continuation_output_path=manager / "unused-continuation.json")
                    harness_stage = SimpleNamespace(pal_checkpoint_capable=False)
                    session_stage = SimpleNamespace(assignment=binding["assignment"])
                    workspace_stage = SimpleNamespace(role="implementation", run_id="run-1")
                    publication = SimpleNamespace(
                        argv=list(attempt.argv),
                        env=dict(attempt.env),
                        pack=binding["pack"],
                        prompt_ref=binding["prompt_ref"],
                        native=attempt,
                    )

                    exited = await worker_exec.execute(command, admission, publication, workspace_stage)
                    collected = await ProcessResult(service.repository, checkpoints).execute(
                        command, admission, pack_stage, publication, harness_stage, session_stage, exited,
                    )
                    with pytest.raises(SubmissionInvariantError, match="durable submission receipt"):
                        await TerminalValidation(service.repository, checkpoints).execute(
                            command, admission, pack_stage, harness_stage, collected, session_stage,
                        )
                    return exited
                finally:
                    serve_task.cancel()
                    with contextlib.suppress(asyncio.CancelledError):
                        await serve_task

        exited = asyncio.run(scenario())
    finally:
        database.close()
        server.shutdown()
        server.server_close()
        shutil.rmtree(manager, ignore_errors=True)

    assert exited.worker_error == "" and exited.owner.returncode == 0
    assert len(requests) == 1
