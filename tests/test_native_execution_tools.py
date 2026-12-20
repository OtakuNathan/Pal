"""Native execution file and shell tools on the Portal tool facet and inside a sandboxed native role."""
from __future__ import annotations

from tests import native_facet_calls as fixture_calls
from tests.test_native_facet_logical import logical_image  # noqa: F401
import asyncio
import contextlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
from typing import Any

import pytest

from pal.bunshin.contracts import AggregateType
from pal.bunshin.native_role_attempt import NativeRoleAttempt
from pal.bunshin.native_tools import write_role_pack
from pal.bunshin.role_protocol import RoleAssignmentState
from pal.bunshin.role_root import issue_role_model
from pal.bunshin.semantic_orchestration.attempt_completion import AttemptCompletion
from pal.bunshin.semantic_orchestration.attempt_process_result import ProcessResult
from pal.bunshin.semantic_orchestration.attempt_terminal_validation import TerminalValidation
from pal.bunshin.semantic_orchestration.role_checkpoints import RoleCheckpoints
from pal.bunshin.worker_processes import WorkerProcesses
from pal.execution.native_tool_facet import (
    close_tool_facet,
    describe_tool_facet,
    lifecycle_tool_facet,
    open_tool_facet,
)
from pal.shared import BunshinInvocationPack
from tests.isolated_demo.developer.test_native_active_tools import _start_model_server, _text_reply, _tool_calls_reply
from tests.test_native_bunshin_role_protocol import (
    _role_launch,
    _make_worker_exec,
    _serve_gateway,
    _setup_manager_runtime,
)


def _write_provider_manifest(root: Path, modules: list[str]) -> None:
    config_dir = root / "config"
    config_dir.mkdir(parents=True, exist_ok=True)
    (config_dir / "native_tool_providers.json").write_text(
        json.dumps({"expose_discovery_builtins": True, "modules": modules}),
        encoding="utf-8",
    )


def _invoke(root: Path, turn_id: str, call_id: str, alias: str, canonical: str, args: dict[str, Any]):
    return fixture_calls.invoke_tool_facet(
        str(root),
        (turn_id, call_id, alias, canonical, json.dumps(args), "direct", 0, 0, 1),
    )


def _aliases(root: Path) -> list[str]:
    described = json.loads(describe_tool_facet(str(root)))
    assert described["ok"] is True, described
    return sorted(item["alias"] for item in described["tools"])


def test_native_receipts_do_not_require_the_schema_compiler():
    script = """
import sys
sys.path.insert(0, sys.argv[1])
from pal.execution.native_tool_facet import FacetReceipt
from pal.execution import EffectOutcome
from pal.shared import RetryDirective
receipt = FacetReceipt("rejected", EffectOutcome.NOT_STARTED, RetryDirective.CORRECT_INPUT)
assert receipt.as_tuple(False) == ("rejected", "not_started", "correct_input")
for name in ("pydantic", "pydantic_core", "pal.execution.contracts", "pal.execution.tool_facade"):
    assert name not in sys.modules, name
from pal.shared import tool_protocol
from pal.execution import EffectOutcome as exported, CapabilityCall
from pal.execution.contracts import CapabilityCall as actual
assert exported is EffectOutcome is tool_protocol.EffectOutcome
assert RetryDirective is tool_protocol.RetryDirective
assert actual is CapabilityCall
"""
    subprocess.run([sys.executable, "-I", "-c", script, str(Path(__file__).resolve().parents[1] / "python")],
                   check=True, timeout=30)


def test_standalone_execution_registration_does_not_load_other_tool_models(tmp_path: Path, logical_image):
    _write_provider_manifest(tmp_path, ["pal.execution.native_tools"])
    script = """
import sys
sys.path.insert(0, sys.argv[1])
import os
from pathlib import Path
from pal.execution import facet_logical
if prefix := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX"):
    facet_logical.installed_executable = lambda: Path(prefix) / "bin/pal-native"
elif build := os.environ.get("PAL_NATIVE_MODEL_BUILD"):
    sys._pal_language_image = str(Path(build).absolute() / "libpal_native_python_channel_image.so")
from pal.execution.native_tool_facet import open_tool_facet, close_tool_facet
assert open_tool_facet(sys.argv[2]) == 0
try:
    assert "pal.execution.io_tool_models" in sys.modules
    assert "pal.execution.generated_tool_models" not in sys.modules
    assert "pal.skill.tool_models" not in sys.modules
    assert "pal.execution.runtime" not in sys.modules
finally:
    assert close_tool_facet(sys.argv[2]) == 0
"""
    subprocess.run([sys.executable, "-I", "-c", script, str(Path(__file__).resolve().parents[1] / "python"),
                    str(tmp_path)], check=True, timeout=30)


def test_execution_facet_enforces_read_before_edit_delivery_custody_and_shell(tmp_path: Path, logical_image, monkeypatch):
    """read_file grants edit authority only after delivery commit; aborted reads grant nothing; write_file and run_shell work."""
    def forbid_python_io(*args, **kwargs):
        raise AssertionError("mounted file operation reached the Python implementation")

    monkeypatch.setattr("pal.execution.file_read.FileReadTool.invoke", forbid_python_io)
    monkeypatch.setattr("pal.execution.file_write.FileWriteTool.invoke", forbid_python_io)
    monkeypatch.setattr("pal.execution.file_edit.FileEditTool.invoke", forbid_python_io)
    monkeypatch.setattr("pal.execution.shell_exec._ShellProcessSupervisor.run", forbid_python_io)
    root = tmp_path / "root"
    root.mkdir()
    _write_provider_manifest(root, ["pal.execution.native_tools"])
    target = tmp_path / "sample.py"
    target.write_text("alpha = 1\nbeta = 2\n", encoding="utf-8")

    assert open_tool_facet(str(root)) == 0
    try:
        assert _aliases(root) == ["edit_file", "inspect_execution_state", "read_file", "run_shell", "write_file"]

        tools = json.loads(describe_tool_facet(str(root)))["tools"]
        assert [(row["alias"], row["mode"]) for row in tools if row.get("inspect_registry")] == [
            ("inspect_execution_state", "indirect")
        ]

        # Calling read_file outside an active turn is rejected cleanly.
        outside = _invoke(root, "turn-0", "c0", "read_file", "op_file_read", {"file_path": str(target)})
        assert outside[0] is True and outside[1] is False and outside[2] == "rejected"
        assert json.loads(outside[4])["error"]["code"] == "missing_execution_lifetime"

        assert lifecycle_tool_facet(str(root), 1, "turn-1") == 0

        # Editing before reading is rejected with NOT_READ.
        before_read = _invoke(
            root, "turn-1", "c1", "edit_file", "op_file_edit",
            {"file_path": str(target), "edits": [{"old_string": "alpha = 1", "new_string": "alpha = 2"}]},
        )
        assert before_read[1] is False and before_read[2] == "rejected"
        assert json.loads(before_read[4])["error"]["code"] == "NOT_READ"

        # Reading, then ABORTING the delivery token, must NOT grant edit authority.
        aborted_read = _invoke(root, "turn-1", "c2", "read_file", "op_file_read", {"file_path": str(target)})
        assert aborted_read[1] is True and aborted_read[11] is not None
        assert fixture_calls.settle_tool_delivery_facet(str(root), aborted_read[11], 2) == 0
        still_unread = _invoke(
            root, "turn-1", "c3", "edit_file", "op_file_edit",
            {"file_path": str(target), "edits": [{"old_string": "alpha = 1", "new_string": "alpha = 2"}]},
        )
        assert still_unread[13][:2] == ("rejected", "not_started")
        assert still_unread[1] is False and still_unread[2] == "rejected"
        assert json.loads(still_unread[4])["error"]["code"] == "NOT_READ"

        # Reading and COMMITTING the delivery grants authority for edit_file.
        committed_read = _invoke(root, "turn-1", "c4", "read_file", "op_file_read", {"file_path": str(target)})
        assert committed_read[13] == ("complete", "applied", None)
        assert committed_read[1] is True and committed_read[11] is not None
        assert fixture_calls.settle_tool_delivery_facet(str(root), committed_read[11], 1) == 0

        edited = _invoke(
            root, "turn-1", "c5", "edit_file", "op_file_edit",
            {"file_path": str(target), "edits": [{"old_string": "alpha = 1", "new_string": "alpha = 10"}]},
        )
        assert edited[1] is True and edited[11] is not None
        assert target.read_text(encoding="utf-8") == "alpha = 10\nbeta = 2\n"
        assert fixture_calls.settle_tool_delivery_facet(str(root), edited[11], 1) == 0

        # Post-edit authority lets a follow-up edit proceed without re-reading.
        edited_again = _invoke(
            root, "turn-1", "c6", "edit_file", "op_file_edit",
            {"file_path": str(target), "edits": [{"old_string": "beta = 2", "new_string": "beta = 20"}]},
        )
        assert edited_again[1] is True and edited_again[11] is not None
        assert target.read_text(encoding="utf-8") == "alpha = 10\nbeta = 20\n"
        assert fixture_calls.settle_tool_delivery_facet(str(root), edited_again[11], 1) == 0

        # write_file creates a brand-new file and rejects overwriting an unread existing file.
        created_path = tmp_path / "nested" / "created.txt"
        created = _invoke(
            root, "turn-1", "c7", "write_file", "op_file_write",
            {"file_path": str(created_path), "content": "hello\n"},
        )
        assert created[1] is True and created_path.read_text(encoding="utf-8") == "hello\n"
        if created[11] is not None:
            assert fixture_calls.settle_tool_delivery_facet(str(root), created[11], 1) == 0

        unread_file = tmp_path / "unread.txt"
        unread_file.write_text("original\n", encoding="utf-8")
        overwrite_unread = _invoke(
            root, "turn-1", "c8", "write_file", "op_file_write",
            {"file_path": str(unread_file), "content": "replaced\n"},
        )
        assert overwrite_unread[1] is False and overwrite_unread[2] == "rejected"
        assert json.loads(overwrite_unread[4])["error"]["code"] == "NOT_READ"

        # run_shell executes and returns a non-idempotent custody token.
        shelled = _invoke(
            root, "turn-1", "c9", "run_shell", "op_exec_shell",
            {"cmd": "printf 'ok-from-shell'", "cwd": str(tmp_path)},
        )
        assert shelled[1] is True and shelled[11] is not None
        assert "ok-from-shell" in shelled[3]
        assert fixture_calls.settle_tool_delivery_facet(str(root), shelled[11], 1) == 0

        assert lifecycle_tool_facet(str(root), 4, "turn-1") == 0
    finally:
        assert close_tool_facet(str(root)) == 0


def test_execution_facet_honors_role_pack_capabilities_and_write_scopes(tmp_path: Path, logical_image):
    """A role root's role_pack.json filters mounted execution tools and enforces workspace write scopes."""
    # Read-only reviewer pack: only op_file_read is mounted.
    reviewer_root = tmp_path / "reviewer"
    reviewer_root.mkdir()
    _write_provider_manifest(reviewer_root, ["pal.execution.native_tools"])
    write_role_pack(
        reviewer_root,
        BunshinInvocationPack(
            invocation_id="rev-1",
            goal="review",
            allowed_capabilities=["op_file_read", "op_bunshin_review_submit"],
        ),
        manager_runtime_root=tmp_path,
    )
    assert open_tool_facet(str(reviewer_root)) == 0
    try:
        assert _aliases(reviewer_root) == ["read_file"]
    finally:
        assert close_tool_facet(str(reviewer_root)) == 0

    # Scoped coder pack: writes inside src/router are allowed; writes outside scope or repo are rejected.
    repo = tmp_path / "repo"
    (repo / "src" / "router").mkdir(parents=True)
    (repo / "src" / "other").mkdir(parents=True)
    allowed_file = repo / "src" / "router" / "a.py"
    forbidden_file = repo / "src" / "other" / "b.py"
    outside_file = tmp_path / "escape.py"
    allowed_file.write_text("x = 1\n", encoding="utf-8")
    forbidden_file.write_text("y = 1\n", encoding="utf-8")

    coder_root = tmp_path / "coder"
    coder_root.mkdir()
    _write_provider_manifest(coder_root, ["pal.execution.native_tools"])
    write_role_pack(
        coder_root,
        BunshinInvocationPack(
            invocation_id="cod-1",
            goal="code",
            allowed_capabilities=["op_file_read", "op_file_edit", "op_file_write"],
            workspace={
                "repo_path": str(repo),
                "write_path_scopes": [{"kind": "directory", "path": "src/router"}],
            },
        ),
        manager_runtime_root=tmp_path,
    )
    assert open_tool_facet(str(coder_root)) == 0
    try:
        assert _aliases(coder_root) == ["edit_file", "read_file", "write_file"]
        assert lifecycle_tool_facet(str(coder_root), 1, "t1") == 0

        # Read both files and commit deliveries.
        for cid, path in (("r1", allowed_file), ("r2", forbidden_file)):
            res = _invoke(coder_root, "t1", cid, "read_file", "op_file_read", {"file_path": str(path)})
            assert res[1] is True and res[11] is not None
            assert fixture_calls.settle_tool_delivery_facet(str(coder_root), res[11], 1) == 0

        # Writing outside write_path_scopes is rejected cleanly.
        denied_scope = _invoke(
            coder_root, "t1", "e1", "edit_file", "op_file_edit",
            {"file_path": str(forbidden_file), "edits": [{"old_string": "y = 1", "new_string": "y = 2"}]},
        )
        assert denied_scope[1] is False and denied_scope[2] == "rejected"
        assert json.loads(denied_scope[4])["error"]["code"] == "outside_write_scope"
        assert forbidden_file.read_text(encoding="utf-8") == "y = 1\n"

        # Writing outside the workspace repo is rejected cleanly.
        denied_outside = _invoke(
            coder_root, "t1", "w1", "write_file", "op_file_write",
            {"file_path": str(outside_file), "content": "nope\n"},
        )
        assert denied_outside[1] is False and denied_outside[2] == "rejected"
        assert json.loads(denied_outside[4])["error"]["code"] == "path_outside_workspace"
        assert not outside_file.exists()

        # Editing inside src/router succeeds.
        ok_edit = _invoke(
            coder_root, "t1", "e2", "edit_file", "op_file_edit",
            {"file_path": str(allowed_file), "edits": [{"old_string": "x = 1", "new_string": "x = 9"}]},
        )
        assert ok_edit[1] is True and ok_edit[11] is not None
        assert allowed_file.read_text(encoding="utf-8") == "x = 9\n"
        assert fixture_calls.settle_tool_delivery_facet(str(coder_root), ok_edit[11], 1) == 0
    finally:
        assert close_tool_facet(str(coder_root)) == 0


def test_native_coder_role_reads_edits_runs_shell_and_submits_end_to_end():
    """Real pal-native in bwrap performs a complete coder cycle: read_file -> edit_file -> run_shell ->
    update_checklist -> submit_candidate -> WorkerExecution/ProcessResult/TerminalValidation/AttemptCompletion."""
    manager = Path(tempfile.mkdtemp(prefix="nx-", dir="/tmp"))
    requests: list[dict[str, Any]] = []
    replies: list[dict[str, Any]] = []

    def respond(payload: dict[str, Any]) -> dict[str, Any]:
        index = len(requests)
        requests.append(payload)
        return replies[index]

    server, upstream_url = _start_model_server(respond)
    database, service, gateway, workspace, binding = _setup_manager_runtime(manager, upstream_url=upstream_url)
    # Reset the repo back to clean HEAD (VALUE = 1) so the native role itself must make the edit!
    router_file = workspace / "src" / "router" / "router.py"
    router_file.write_text("VALUE = 1\n", encoding="utf-8")
    # Grant file + shell + workflow capabilities to this native coder role.
    pack_dict = binding["pack"].to_dict()
    pack_dict["allowed_capabilities"] = [
        "op_file_read",
        "op_file_edit",
        "op_file_write",
        "op_exec_shell",
        "op_bunshin_update_checklist",
        "op_bunshin_candidate_submit",
    ]
    pack = BunshinInvocationPack.from_dict(pack_dict)
    replies.extend(
        [
            _tool_calls_reply("r1", [("c1", "read_file", {"file_path": str(router_file)})]),
            _tool_calls_reply(
                "r2",
                [("c2", "edit_file", {"file_path": str(router_file), "edits": [{"old_string": "VALUE = 1", "new_string": "VALUE = 42"}]})],
            ),
            _tool_calls_reply(
                "r3",
                [("c3", "run_shell", {"cmd": f"{sys.executable} -c \"import pathlib; assert 'VALUE = 42' in pathlib.Path('{router_file}').read_text(); print('verified-42')\""})],
            ),
            _tool_calls_reply(
                "r4",
                [("c4", "update_checklist", {"plan": [{"step": "edit and verify router.py", "status": "completed"}]})],
            ),
            _tool_calls_reply("r5", [("c5", "submit_candidate", {})]),
            _text_reply("r6", "Updated VALUE to 42, verified via shell, and submitted the candidate."),
        ]
    )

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
                        pack=pack,
                        model=issue_role_model(manager, pack.metadata),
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
                        effect={"effect_key": "e-coder"},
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
                        pack=pack,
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
                    return exited, validated, completed
                finally:
                    serve_task.cancel()
                    with contextlib.suppress(asyncio.CancelledError):
                        await serve_task

        exited, validated, (terminal, _prompt_ref, terminal_ref) = asyncio.run(scenario())
        assert router_file.read_text(encoding="utf-8") == "VALUE = 42\n"
        submission = service.artifacts.read_json(validated.assignment_after_process["submission_artifact_ref"])
        assert submission["files_changed"] == ["src/router/router.py"], submission
    finally:
        database.close()
        server.shutdown()
        server.server_close()
        shutil.rmtree(manager, ignore_errors=True)

    assert exited.worker_error == "" and exited.owner.returncode == 0
    assert len(requests) == 6
    # Verify the model actually saw shell output 'verified-42' in round 4's tool message.
    tool_texts = [
        json.dumps(msg.get("content"), ensure_ascii=False)
        for msg in requests[3].get("messages", [])
        if msg.get("role") == "tool"
    ]
    assert any("verified-42" in text for text in tool_texts), tool_texts
    assert validated.assignment_after_process["state"] == RoleAssignmentState.RESULT_RECORDED.value
    assert terminal["payload"]["status"] == "completed"
    assert terminal_ref.sha256


def test_native_coder_role_with_exact_file_scope_edits_through_mounted_editor():
    """Single-file scoped coder role mounts repo read-only and commits its edit via the companion file editor."""
    manager = Path(tempfile.mkdtemp(prefix="nm-", dir="/tmp"))
    requests: list[dict[str, Any]] = []
    replies: list[dict[str, Any]] = []

    def respond(payload: dict[str, Any]) -> dict[str, Any]:
        index = len(requests)
        requests.append(payload)
        return replies[index]

    server, upstream_url = _start_model_server(respond)
    database, service, gateway, workspace, binding = _setup_manager_runtime(manager, upstream_url=upstream_url)
    router_file = workspace / "src" / "router" / "router.py"
    router_file.write_text("VALUE = 1\n", encoding="utf-8")
    sibling_file = workspace / "README.md"
    pack_dict = binding["pack"].to_dict()
    pack_dict["allowed_capabilities"] = [
        "op_file_read",
        "op_file_edit",
        "op_exec_shell",
        "op_bunshin_update_checklist",
        "op_bunshin_candidate_submit",
    ]
    pack_dict["workspace"]["coder_repository_read"] = True
    pack_dict["workspace"]["write_path_scopes"] = [{"kind": "file", "path": "src/router/router.py"}]
    pack = BunshinInvocationPack.from_dict(pack_dict)
    replies.extend(
        [
            # Prove the repo itself is mounted read-only inside the sandbox (raw shell write fails with EROFS/PermissionError).
            _tool_calls_reply(
                "r1",
                [("c1", "run_shell", {"cmd": f"{sys.executable} -c \"import pathlib, stat\nfor fd in pathlib.Path('/proc/self/fd').iterdir():\n if int(fd.name) > 2 and fd.exists():\n  assert not stat.S_ISSOCK(fd.stat().st_mode), fd\nprint('no-control-fds')\ntry:\n pathlib.Path('{router_file}').write_text('raw')\n raise SystemExit(1)\nexcept OSError:\n print('repo-is-ro')\""})],
            ),
            _tool_calls_reply("r2", [("c2", "read_file", {"file_path": str(router_file)})]),
            _tool_calls_reply(
                "r3",
                [("c3", "edit_file", {"file_path": str(router_file), "edits": [{"old_string": "VALUE = 1", "new_string": "VALUE = 99"}]})],
            ),
            _tool_calls_reply("r4", [("c4", "update_checklist", {"plan": [{"step": "edit via companion", "status": "completed"}]})]),
            _tool_calls_reply("r5", [("c5", "submit_candidate", {})]),
            _text_reply("r6", "Edited through mounted companion editor."),
        ]
    )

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
                        pack=pack,
                        model=issue_role_model(manager, pack.metadata),
                        manager_database=manager / "pal.sqlite3",
                        **_role_launch(),
                        role_gateway_token=binding["access_token"],
                    )
                    assert "bwrap_companion.py" in " ".join(attempt.argv)
                    checkpoints = RoleCheckpoints(
                        artifacts=service.artifacts,
                        inject_skill=None,
                        repository=service.repository,
                        runtime_root=manager,
                    )
                    worker_exec = _make_worker_exec(service.repository, WorkerProcesses())
                    command = SimpleNamespace(
                        effect={"effect_key": "e-mounted"},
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
                        pack=pack,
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
                    return exited, validated, completed
                finally:
                    serve_task.cancel()
                    with contextlib.suppress(asyncio.CancelledError):
                        await serve_task

        exited, validated, (terminal, _prompt_ref, terminal_ref) = asyncio.run(scenario())
        assert router_file.read_text(encoding="utf-8") == "VALUE = 99\n"
        assert sibling_file.read_text(encoding="utf-8") == "gateway\n"
        submission = service.artifacts.read_json(validated.assignment_after_process["submission_artifact_ref"])
        assert submission["files_changed"] == ["src/router/router.py"], submission
    finally:
        database.close()
        server.shutdown()
        server.server_close()
        shutil.rmtree(manager, ignore_errors=True)

    assert exited.worker_error == "" and exited.owner.returncode == 0
    assert len(requests) == 6
    tool_texts = [
        json.dumps(msg.get("content"), ensure_ascii=False)
        for msg in requests[1].get("messages", [])
        if msg.get("role") == "tool"
    ]
    assert any("no-control-fds" in text for text in tool_texts), tool_texts
    assert any("repo-is-ro" in text for text in tool_texts), tool_texts
    assert validated.assignment_after_process["state"] == RoleAssignmentState.RESULT_RECORDED.value
    assert terminal["payload"]["status"] == "completed"
    assert terminal_ref.sha256


def test_installed_shell_module_selection_requires_roster_grant(tmp_path, monkeypatch, caplog):
    import sys
    from pal.execution import native_tool_facet

    _write_provider_manifest(tmp_path, ["pal_shell_native.native_tools"])
    monkeypatch.setattr(sys, "_pal_language_image", str(tmp_path / "image.so"), raising=False)
    monkeypatch.setattr(native_tool_facet, "_load_provider", lambda entry: pytest.fail(f"unexpected import {entry}"))
    assert open_tool_facet(str(tmp_path)) != 0
    assert "requires an installed extension grant" in caplog.text


@pytest.mark.parametrize("change", ["description", "canonical", "provider_schema", "output_schema", "missing"])
def test_registration_freezes_execution_input_only(tmp_path, logical_image, monkeypatch, caplog, change):
    from dataclasses import replace
    from pal.execution import native_tools

    original = native_tools.register_native_tools

    def provider(register, root, policy):
        def publish(desc, handler):
            if desc.alias == "run_shell":
                if change == "missing":
                    return
                value = "changed" if change in ("description", "canonical") else {"type": "object"}
                desc = replace(desc, **{change: value})
            register(desc, handler)
        return original(publish, root, policy)

    _write_provider_manifest(tmp_path, ["pal.execution.native_tools"])
    monkeypatch.setattr(native_tools, "register_native_tools", provider)
    key = str(tmp_path)
    status = open_tool_facet(key)
    try:
        if change == "output_schema":
            assert status == 0
            assert "run_shell" in _aliases(tmp_path)
        else:
            assert status != 0
            reason = "missing frozen execution tool" if change == "missing" else "frozen execution tool contract changed"
            assert f"{reason}: run_shell" in caplog.text
    finally:
        if status == 0:
            assert close_tool_facet(key) == 0


def test_validation_schema_cache_does_not_pin_retired_tool_classes():
    import gc
    import weakref

    from pal.execution.tool_facade import StrictToolModel, model_validation_schema

    def mount():
        class EphemeralContract(StrictToolModel):
            argument: str

        schema = model_validation_schema(EphemeralContract)
        assert model_validation_schema(EphemeralContract) is schema
        return weakref.ref(EphemeralContract), schema

    contract, schema = mount()
    gc.collect()
    assert contract() is None
    assert "argument" in schema["properties"]
