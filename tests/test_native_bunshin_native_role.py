"""A Bunshin role as a pal-native child process, driven over its channel socket."""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import threading
from concurrent.futures import ThreadPoolExecutor
from types import SimpleNamespace
from typing import Any
from unittest.mock import MagicMock

import pytest

from pal.bunshin.harnesses import BunshinHarnessRegistryGeneration
from pal.shared import BunshinInvocationPack

from pal.bunshin.native_role import TERMINAL_FRAMES, NativeRoleProcess, RoleIdentity, role_command, role_events
from pal.bunshin.role_model_front import ModelFront
from pal.bunshin.role_root import build_role_root, issue_role_model, write_role_endpoint
from pal.foundation import PalV2Database
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from pal.llm.secret_store import EncryptedFileSecretStore, SecretRef
from pal.skill.contracts import SkillDescriptor
from pal.skill.models import SkillModel
from pal.skill.repository import SkillRepository
from tests.isolated_demo.developer.test_native_active_tools import _message_texts, _start_model_server, _text_reply, _tool_calls_reply
from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION, _build
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment


def _language_paths() -> tuple[Path, ...]:
    checkout = Path(__file__).resolve().parents[1]
    return (checkout / "python", checkout)


def _role_root(path: Path, url: str, *, endpoint: LLMEndpointSpec | None = None) -> tuple[Path, Path]:
    """A role's private runtime root: native storage, the model endpoint, its channel and its tools.

    Without ``endpoint`` the storage takes the fixture's own hand-written row; with it, the row
    ``role_root`` writes for one of the Manager's endpoints, re-addressed to ``url``.
    """
    root = path / "role-root"
    root.mkdir(mode=0o700)
    completed = subprocess.run([str(_build() / "pal-native"), "init-storage", "--runtime-root", str(root)], capture_output=True, text=True, timeout=60)
    assert completed.returncode == 0, (completed.stdout, completed.stderr)
    database = root / "pal.sqlite3"
    with sqlite3.connect(database) as connection:
        if endpoint is None:
            # The native storage schema: the same columns the endpoint writer declares today.
            connection.execute(
                "INSERT INTO llm_endpoints(endpoint_id,provider,model_id,display_name,wire_shape,transport,base_url,auth_kind,credential_ref,"
                "context_window,max_output_tokens,thinking_levels_blob,default_thinking_level,supports_tools,supports_streaming,supports_vision,"
                "input_modalities_blob,output_modalities_blob,priority,enabled,capabilities_blob,notes,created_at,updated_at) "
                "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                ("fixture-offline", "fixture", "offline", None, "openai_completion", "http", url, "api_key_ref", "PAL_SYNTHETIC_HOST_KEY", 4096, 64,
                 '["off","low","high"]', "off", 0, 0, 0, '["text"]', '["text"]', 0, 1, json.dumps(DECLARATION), None, "fixture", "fixture"),
            )
            connection.execute("DELETE FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'")
            connection.execute("INSERT INTO pal_runtime_settings VALUES('active_llm_endpoint_id','fixture-offline','fixture')")
        else:
            write_role_endpoint(connection, endpoint, base_url=url, credential_ref="PAL_SYNTHETIC_HOST_KEY")
        connection.execute("DELETE FROM channel_endpoints")
        connection.execute(
            "INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
            ("role", "socket", str(root / "role.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None),
        )
    (root / "config.toml").write_text(
        "[budget]\ncontext_margin_min=16\nfallback_max_output_tokens=64\n[llm]\nrequest_timeout_seconds=3\n", encoding="utf-8",
    )
    # The role's own copy of the plugin table, written by the plugin's writer and closed before the role starts.
    writer = PalV2Database(database)
    writer.initialize([SkillModel])
    try:
        SkillRepository().upsert_skill(SkillDescriptor(
            skill_id="deploy-checks", module_id="plugin", title="Deploy checks", summary="Run the deploy checks before a release.",
            manual_text="Run the deploy checks, then read every result.", activation_terms=("deploy", "release"),
        ))
    finally:
        writer.close()
    (root / "config").mkdir(parents=True, exist_ok=True)
    (root / "config" / "native_tool_providers.json").write_text(
        json.dumps({"protocol": "pal.sidecar.v1", "providers": {}, "role": ["skill"]}), encoding="utf-8",
    )
    return root, root / "role.sock"


def test_a_role_is_the_resident_graph_with_another_channel(tmp_path, request):
    state = {"round": 0}

    def handle_model(req: dict):
        state["round"] += 1
        text = _message_texts(req)
        if state["round"] == 1:
            names = [tool["function"]["name"] for tool in req.get("tools", [])]
            assert names == ["call_tool", "man_tool", "read_result_snapshot", "search_tools"], names
            return _tool_calls_reply("r1", [("r-search", "call_tool", {"alias": "search_skills", "arguments": {"query": "deploy"}})], content="Checking.")
        state["searched"] = "Skill search:" in text and '"name":"deploy-checks"' in text
        return _text_reply("r2", "Role turn succeeded.")

    server, url = _start_model_server(handle_model)
    try:
        root, socket_path = _role_root(tmp_path, url)
        command = role_command(_build() / "pal-native", root, python=Path(sys.executable), language_paths=_language_paths(), socket_path=socket_path)
        role = NativeRoleProcess(command, environment=_edge_environment())
        request.addfinalizer(role.close)
        ready = role.start()
        assert ready["event"] == "ready" and ready["channel_endpoint"] == "role" and ready["common_resident"] is True
        frames = role.submit("look up the deploy checks skill and use it", request_id="role-1")
        status, stderr = role.close()
        assert status == 0, stderr
        assert state == {"round": 2, "searched": True}
        assert frames[-1]["type"] in TERMINAL_FRAMES and frames[-1]["type"] != "error"
        text = "".join(frame.get("text", "") for frame in frames if isinstance(frame.get("text"), str))
        assert text == "Checking.Role turn succeeded.", frames
        assert [f["finish_reason"] for f in frames if f["type"] == "llm_done"] == ["tool_calls", "stop"]
        events = role_events(frames, IDENTITY)
        assert [e["event_kind"] for e in events] == ["progress", "progress", "terminal"]
        assert events[-1]["payload"]["summary"] == "Role turn succeeded."
    finally:
        server.shutdown()
        server.server_close()


def test_a_role_whose_root_is_not_ready_refuses_with_the_resident_diagnostic(tmp_path):
    root = tmp_path / "empty-root"
    root.mkdir(mode=0o700)
    command = role_command(_build() / "pal-native", root, python=Path(sys.executable), language_paths=_language_paths(), socket_path=root / "role.sock")
    with pytest.raises(RuntimeError, match="the role resident refused to start"):
        NativeRoleProcess(command, environment=_edge_environment()).start()


IDENTITY = RoleIdentity(bunshin_id="role-1", run_id="run-1", invocation_id="inv-1", workflow_id="wf", bunshin_profile="implementation")


def test_role_echo_is_presentation_only_and_cannot_follow_terminal():
    echo = {"type": "tool_echo", "text": "private preview", "status": "failed"}
    reply = [{"type": "text_delta", "text": "ok"}, {"type": "done", "finish_reason": "stop"}]
    events = role_events([echo, reply[0], echo, reply[1]], IDENTITY)
    assert [row["event_kind"] for row in events] == ["progress", "terminal"]
    assert events[0]["payload"]["text"] == events[1]["payload"]["summary"] == "ok"
    assert events[1]["payload"]["status"] == "completed"
    with pytest.raises(ValueError, match="frame after the terminal one"):
        role_events([*reply, echo], IDENTITY)


def test_channel_frames_become_the_worker_events_the_manager_already_reads():
    frames = [{"type": "text_delta", "text": "Run "}, {"type": "text_delta", "text": "checks."}, {"type": "llm_done", "finish_reason": "stop"}]
    events = role_events(frames, IDENTITY)
    assert [event["event_kind"] for event in events] == ["progress", "progress", "terminal"]
    assert all(event["type"] == "event" and event["invocation_id"] == "inv-1" and event["workflow_id"] == "wf" for event in events)
    assert events[0]["payload"] == {"phase": "reply_text", "text": "Run "}
    completed = events[-1]["payload"]
    assert completed["status"] == "completed" and completed["user_feedback"] == completed["summary"] == "Run checks."
    failed = role_events([{"type": "error", "error_text": "boom"}], IDENTITY)[-1]
    assert failed["event_kind"] == "terminal" and failed["payload"]["status"] == "failed" and failed["payload"]["summary"] == "boom"
    # What nothing knows is refused, not dropped; neither is a frame after the end.
    with pytest.raises(ValueError, match="unknown role channel frame: tool_call"):
        role_events([{"type": "tool_call"}], IDENTITY)
    with pytest.raises(ValueError, match="frame after the terminal one"):
        role_events([{"type": "done"}, {"type": "text_delta", "text": "late"}], IDENTITY)
    # A turn a cancel stopped closes with the resident's own two frames and is the worker's cooperative cancel.
    stopped = [{"type": "llm_error", "error_text": "interrupted"}, {"type": "llm_done", "finish_reason": "interrupted"}]
    killed = role_events(stopped, IDENTITY, cancel={"reason": "operator", "unit_id": "u1", "invocation_id": ""})[-1]["payload"]
    assert killed == {
        "status": "killed", "summary": "operator", "reason": "operator", "cooperative_cancel": True, "unit_id": "u1", "task_lessons": [], "system_lessons": [],
    }
    # Interrupted at the socket with no cancel through the bridge: said so, and not called cooperative.
    assert role_events(stopped, IDENTITY)[-1]["payload"] == {
        "status": "killed", "summary": "the role resident's turn was interrupted", "reason": "interrupted", "task_lessons": [], "system_lessons": [],
    }
    # Any other abort or ending is refused like an unknown frame.
    with pytest.raises(ValueError, match="unknown role channel frame: llm_error"):
        role_events([{"type": "llm_error", "error_text": "provider down"}, {"type": "error", "error_text": "provider down"}], IDENTITY)
    with pytest.raises(ValueError, match="unknown role channel ending: 'length'"):
        role_events([{"type": "llm_done", "finish_reason": "length"}], IDENTITY)
    with pytest.raises(ValueError, match="frame after the terminal one"):
        role_events(stopped + [{"type": "done"}], IDENTITY)


class _Recording(NativeRoleProcess):
    """The bridge with the texts it sent kept, to see which control words it used."""

    def __init__(self, command, *, environment=None) -> None:
        super().__init__(command, environment=environment)
        self.sent: list[str] = []

    def _turn(self, text: str, *, request_id: str, timeout_seconds: float) -> list[dict]:
        self.sent.append(text)
        return super()._turn(text, request_id=request_id, timeout_seconds=timeout_seconds)


def test_cancel_stops_the_turn_over_the_channel_and_the_resident_serves_on(tmp_path, request):
    entered, release = threading.Event(), threading.Event()

    def handle_model(req: dict):
        entered.set()
        release.wait(15)
        return _text_reply("late", "too late")

    server, url = _start_model_server(handle_model)
    try:
        root, socket_path = _role_root(tmp_path, url)
        command = role_command(_build() / "pal-native", root, python=Path(sys.executable), language_paths=_language_paths(), socket_path=socket_path)
        role = _Recording(command, environment=_edge_environment())
        request.addfinalizer(role.close)
        role.start()
        with ThreadPoolExecutor(max_workers=1) as pool:
            submitting = pool.submit(role.submit, "take your time", request_id="role-1")
            assert entered.wait(30)
            with pytest.raises(RuntimeError, match="no path for control 'restart'"):
                role.control({"type": "restart"})
            with pytest.raises(RuntimeError, match="already has a turn in flight: role-1"):
                role.submit("a second turn", request_id="role-2")
            assert role.control({"type": "cancel_requested", "payload": {"reason": "operator"}}) is True
            # The provider's terminal must still join before the interrupted turn can publish its durable closure.
            assert not submitting.done()
            release.set()
            frames = submitting.result(timeout=30)
        assert frames == [
            {"type": "llm_error", "request_id": "role-1", "error_text": "interrupted"},
            {"type": "llm_done", "request_id": "role-1", "finish_reason": "interrupted"},
        ], frames
        events = role_events(frames, IDENTITY, cancel={"reason": "operator"})
        assert [event["event_kind"] for event in events] == ["terminal"]
        assert events[0]["payload"] == {
            "status": "killed", "summary": "operator", "reason": "operator", "cooperative_cancel": True, "task_lessons": [], "system_lessons": [],
        }
        # A stopped turn is not a stopped resident: with nothing in flight a cancel has nothing to stop,
        # the next turn is served, and the close is the dialogue's own /quit, the one a sandbox lets through.
        assert role.control({"type": "cancel"}) is False
        served = role_events(role.submit("after the cancel", request_id="role-3"), IDENTITY)
        assert served[-1]["payload"]["status"] == "completed" and served[-1]["payload"]["user_feedback"] == "too late"
        status, stderr = role.close()
        assert (status, stderr) == (0, "")
        assert role.sent == ["take your time", "/interrupt", "/interrupt", "after the cancel", "/quit"]
    finally:
        release.set()
        server.shutdown()
        server.server_close()


def test_a_cancel_that_outruns_its_turn_is_asked_again_until_the_resident_has_it(tmp_path, request):
    release = threading.Event()
    held, first_interrupt = threading.Event(), threading.Event()

    def handle_model(req: dict):
        release.wait(15)
        return _text_reply("late", "too late")

    class Outrun(NativeRoleProcess):
        """The first interrupt reaches the resident before the delayed user message."""

        def _turn(self, text: str, *, request_id: str, timeout_seconds: float) -> list[dict]:
            if not text.startswith("/"):
                held.set()
                assert first_interrupt.wait(10)
            frames = super()._turn(text, request_id=request_id, timeout_seconds=timeout_seconds)
            if text == "/interrupt":
                first_interrupt.set()
            return frames

    server, url = _start_model_server(handle_model)
    try:
        root, socket_path = _role_root(tmp_path, url)
        command = role_command(_build() / "pal-native", root, python=Path(sys.executable), language_paths=_language_paths(), socket_path=socket_path)
        role = Outrun(command, environment=_edge_environment())
        request.addfinalizer(role.close)
        role.start()
        with ThreadPoolExecutor(max_workers=2) as pool:
            submitting = pool.submit(role.submit, "take your time", request_id="role-1")
            assert held.wait(5)  # submit owns the turn before the control can overtake its write
            # The first answer is "No active turn": not final while the bridge still holds the turn.
            asking = pool.submit(role.control, {"type": "cancel_requested", "payload": {"reason": "operator"}})
            assert asking.result(timeout=30) is True
            # Stopped at its first safe boundary, the turn may never reach the model.
            release.set()
            frames = submitting.result(timeout=30)
        assert frames[-2:] == [
            {"type": "llm_error", "request_id": "role-1", "error_text": "interrupted"},
            {"type": "llm_done", "request_id": "role-1", "finish_reason": "interrupted"},
        ], frames
        assert role_events(frames, IDENTITY, cancel={"reason": "operator"})[-1]["payload"]["status"] == "killed"
        status, stderr = role.close()
        assert (status, stderr) == (0, "")
    finally:
        release.set()
        server.shutdown()
        server.server_close()


def _manager_root() -> tuple[Path, PalV2Database]:
    """The Manager's own runtime root, short enough to hold a role's resident: its tables on its storage."""
    root = Path(tempfile.mkdtemp(prefix="pal-mgr-", dir="/tmp"))
    database = PalV2Database(root / "pal.sqlite3")
    database.initialize((LLMEndpointModel, PalRuntimeSettingModel, SkillModel))
    return root, database


def test_a_sandboxed_role_runs_on_a_root_the_manager_built(monkeypatch):
    """Two attempts of one session, each on the root the Manager built for it."""
    from tests.test_native_bunshin_role_model_front import _sandboxed

    monkeypatch.delenv("FIXTURE_KEY", raising=False)
    requests: list[dict] = []

    def handle_model(req: dict):
        requests.append(req)
        if len(requests) == 1:
            return _tool_calls_reply("r1", [("r-search", "call_tool", {"alias": "search_skills", "arguments": {"query": "deploy"}})])
        if len(requests) == 2:
            return _text_reply("r2", "Role turn succeeded.")
        return _text_reply(f"r{len(requests)}", "Second turn done.")

    server, url = _start_model_server(handle_model)
    manager, database = _manager_root()
    try:
        LLMEndpointRepository().upsert(
            provider="openai", model_id="coder", wire_shape="openai_completion", base_url=url, auth_kind="api_key_ref", credential_ref="FIXTURE_KEY",
            thinking_levels_blob=["off"], default_thinking_level="off", capabilities_blob=DECLARATION,
        )
        RuntimeSettingRepository().set_active_llm_endpoint_id("openai-coder")
        EncryptedFileSecretStore(manager / "secrets.json").set_secret(SecretRef("FIXTURE_KEY"), "the managers key")
        SkillRepository().upsert_skill(SkillDescriptor(
            skill_id="deploy-checks", module_id="plugin", title="Deploy checks", summary="Run the deploy checks before a release.",
            manual_text="Run the deploy checks, then read every result.", activation_terms=("deploy", "release"),
        ))

        def attempt(text: str) -> list[dict]:
            issued = issue_role_model(manager, {})
            root = build_role_root(
                manager, "inv_228d70bb62b0abcd", issued, native_binary=_build() / "pal-native", manager_database=manager / "pal.sqlite3",
                tool_providers=("pal.plugins_builtin.skill.native_tools",),
            )
            front = ModelFront(issued.upstream, socket_path=root.entry_socket)
            front.start()
            try:
                command = _sandboxed(
                    role_command(_build() / "pal-native", root.path, python=Path(sys.executable), language_paths=_language_paths(), socket_path=root.channel_socket),
                    root.path,
                )
                role = NativeRoleProcess(command, environment={**_edge_environment(), **root.environment(front.token)})
                role.start()
                try:
                    return role.submit(text, request_id=f"role-{len(requests) + 1}")
                finally:
                    status, stderr = role.close()
                    assert status == 0, stderr
            finally:
                front.close()

        first = attempt("look up the deploy checks skill and use it")
        second = attempt("which skill did you look up a moment ago?")
    finally:
        database.close()
        server.shutdown()
        server.server_close()
        shutil.rmtree(manager)

    assert role_events(first, IDENTITY)[-1]["payload"]["user_feedback"] == "Role turn succeeded."
    assert role_events(second, IDENTITY)[-1]["payload"]["user_feedback"] == "Second turn done."
    # The skill the role searched for is the one borrowed from the Manager's own table.
    searched = _message_texts(requests[1])
    assert "Skill search:" in searched and '"name":"deploy-checks"' in searched
    # The second attempt started on the same root, and the resident brought the session's own history: its first
    # request carries the earlier turn, the tool result included.
    later = _message_texts(requests[2])
    assert "look up the deploy checks skill and use it" in later and "Role turn succeeded." in later and '"name":"deploy-checks"' in later


@pytest.mark.skipif(sys.platform != "linux" or not shutil.which("bwrap"), reason="requires bubblewrap")
def test_an_attempt_the_manager_owns_is_started_driven_cancelled_and_closed_from_outside(monkeypatch, tmp_path):
    """One attempt, made by `NativeRoleAttempt` and run under the process owner the Manager gives every worker."""
    import asyncio
    import threading

    from pal.bunshin import sandbox
    from pal.bunshin.native_role_attempt import NativeRoleAttempt
    from pal.bunshin.process_lifecycle import WorkerProcessOwner
    from pal.bunshin.workspace_resources import WorkspaceLockRegistry
    from pal.shared import BunshinInvocationPack

    monkeypatch.delenv("FIXTURE_KEY", raising=False)
    monkeypatch.setenv("PAL_BUNSHIN_SANDBOX", "1")
    monkeypatch.setenv("PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT", str(tmp_path / "scratch"))
    requests: list[dict] = []
    held, first_interrupt = threading.Event(), threading.Event()

    def handle_model(req: dict):
        requests.append(req)
        if len(requests) == 2:
            # A request in flight when the cancel arrives: the provider's terminal joins only on release.
            held.set()
            release.wait(30)
            return _text_reply("r2", "A reply that arrives too late.")
        return _text_reply(f"r{len(requests)}", "First turn done." if len(requests) == 1 else "Still up after the cancel.")

    release = threading.Event()
    server, url = _start_model_server(handle_model)
    manager, database = _manager_root()
    attempt = None
    try:
        LLMEndpointRepository().upsert(
            provider="openai", model_id="coder", wire_shape="openai_completion", base_url=url, auth_kind="api_key_ref", credential_ref="FIXTURE_KEY",
            thinking_levels_blob=["off"], default_thinking_level="off", capabilities_blob=DECLARATION,
        )
        RuntimeSettingRepository().set_active_llm_endpoint_id("openai-coder")
        EncryptedFileSecretStore(manager / "secrets.json").set_secret(SecretRef("FIXTURE_KEY"), "the managers key")
        repo = tmp_path / "repo"
        repo.mkdir()
        # The attempt's pack, bound as the pipeline binds it: its sandbox metadata makes the launch line.
        pack = sandbox.with_bunshin_sandbox_metadata(
            manager, BunshinInvocationPack(invocation_id="inv-1", goal="g", workspace={"repo_path": str(repo)}, metadata={"bunshin": {"workflow_id": "wf-1"}}),
            run_id="run-1",
        )
        attempt = NativeRoleAttempt.start(
            runtime_root=manager, invocation_id="inv-1", run_id="run-1", pack=pack, model=issue_role_model(manager, {}),
            native_binary=_build() / "pal-native", manager_database=manager / "pal.sqlite3", python=Path(sys.executable), language_paths=_language_paths(),
        )
        argv, env = list(attempt.argv), dict(attempt.env)

        async def run() -> tuple[str, list[dict], list[dict], list[dict], int, bytes]:
            owner = WorkerProcessOwner(
                argv=tuple(argv), env=env, invocation_id="inv-1", run_id="run-1", workspace=None, workspace_locks=WorkspaceLockRegistry(),
                on_started=lambda _owner: None, on_registered=lambda _owner: None, on_unregistered=lambda _owner: None, reap_timeout_seconds=20.0,
            )
            async with owner:
                try:
                    ready = await anext(owner.stdout_lines())
                except StopAsyncIteration:
                    ready = ""
                first = [event async for event in attempt.driver.events("first turn", request_id="role-1")]

                async def cancel_once_the_provider_holds_it() -> None:
                    while not held.is_set():
                        await asyncio.sleep(0.05)
                    assert await attempt.driver.cancel({"type": "cancel", "reason": "the workflow was paused", "invocation_id": "inv-1"})
                    release.set()

                second: list[dict] = []
                cancelling = asyncio.create_task(cancel_once_the_provider_holds_it())
                async for event in attempt.driver.events("a turn to cancel", request_id="role-2"):
                    second.append(event)
                await cancelling
                third = [event async for event in attempt.driver.events("still there?", request_id="role-3")]
                assert await attempt.driver.close() == ""
                code = await owner.wait()
            return ready, first, second, third, code, owner.stderr

        try:
            ready, first, second, third, code, stderr = asyncio.run(run())
        finally:
            attempt.close()
            # The entry is stopped with the attempt; the root stays for the session's next attempt.
            kept = attempt.root.path.is_dir()
    finally:
        database.close()
        server.shutdown()
        server.server_close()
        shutil.rmtree(manager)

    # The resident was ready, and left the dialogue's own way: a clean exit, nothing on stderr.
    assert ready and json.loads(ready)["event"] == "ready" and code == 0 and not stderr, (code, stderr, ready)
    # Three turns on one resident: an answer, a stopped turn in the worker's own cancel shape, and another answer.
    assert [(event["event_kind"], event["payload"].get("status")) for event in first] == [("progress", None), ("terminal", "completed")]
    assert first[-1]["payload"]["user_feedback"] == "First turn done."
    assert second[-1]["event_kind"] == "terminal"
    cancelled = second[-1]["payload"]
    assert (cancelled["status"], cancelled["reason"], cancelled["summary"], cancelled["cooperative_cancel"], cancelled["invocation_id"]) == (
        "killed", "the workflow was paused", "the workflow was paused", True, "inv-1",
    )
    assert third[-1]["payload"]["user_feedback"] == "Still up after the cancel."
    # The events carry the binding the worker's own reporter puts on them.
    assert {first[-1]["bunshin_id"], first[-1]["invocation_id"], first[-1]["workflow_id"], first[-1]["run_id"]} == {"inv-1", "inv-1", "wf-1", "run-1"}
    assert len(requests) == 3
    # What the role's process was given: its entry's token and socket, and a root of its own, not the Manager's.
    assert (env["PAL_ROLE_MODEL_TOKEN"], env["PAL_NATIVE_MODEL_ENTRY_SOCKET"]) == (attempt.entry.token, str(attempt.root.entry_socket))
    assert env["PAL_BUNSHIN_RUNTIME_ROOT"] == str(attempt.root.path.resolve()) and env["PAL_BUNSHIN_SANDBOXED"] == "1"
    bound = [argv[index + 1] for index, item in enumerate(argv) if item in {"--bind", "--ro-bind"}]
    assert str(attempt.root.path) in bound and str(repo) in bound
    # The language its tool providers are written in, by its installed spelling and its import roots.
    for named in (Path(sys.executable).absolute(), *_language_paths()):
        assert str(named) in bound
    assert str(manager / "pal.sqlite3") not in " ".join(argv) and str(manager / "secrets.json") not in " ".join(argv)
    assert kept


def _stage_execution(published: list[dict], processes: Any) -> Any:
    """`WorkerExecution` as the Manager composes it, with the process registry real and the rest stood in."""
    import asyncio
    from contextlib import asynccontextmanager
    from unittest.mock import MagicMock

    from pal.bunshin.semantic_orchestration.attempt_worker_execution import WorkerExecution

    @asynccontextmanager
    async def shell(owner: Any, *, run_id: str) -> Any:
        # The real shell also holds a coroutine-run permit; this one only starts and stops the process.
        async with owner:
            yield

    async def publish(event: dict) -> None:
        published.append(event)

    async def beat(*_args: Any) -> None:
        await asyncio.sleep(3600)

    leases = SimpleNamespace(lease_heartbeat=lambda *_args: beat())
    return WorkerExecution(processes, publish, None, MagicMock(), leases, SimpleNamespace(process_shell=shell), None, MagicMock())


_STAGE_COMMAND = SimpleNamespace(effect={"effect_key": "native-effect"}, fencing_token=1, invocation_id="inv-1", lease_resource="l", snapshot=MagicMock())
_STAGE_ADMISSION = SimpleNamespace(
    assignment_lease=SimpleNamespace(fencing_token=1), assignment_lease_resource="a", attempt={"assignment_id": "assignment-a", "attempt_id": "attempt-a"},
)


@pytest.mark.skipif(sys.platform != "linux" or not shutil.which("bwrap"), reason="requires bubblewrap")
@pytest.mark.parametrize("tool_round", [False, True])
def test_the_worker_execution_stage_runs_a_native_attempt_and_takes_the_managers_cancel_to_the_channel(
    monkeypatch, tmp_path, tool_round,
):
    """The pipeline's own stage: the events it collects and publishes, the control route it registers, the entry it puts away."""
    import asyncio
    import threading

    from pal.bunshin import sandbox
    from pal.bunshin.native_role_attempt import NativeRoleAttempt
    from pal.bunshin.worker_processes import WorkerProcesses
    from pal.shared import BunshinInvocationPack

    monkeypatch.delenv("FIXTURE_KEY", raising=False)
    monkeypatch.setenv("PAL_BUNSHIN_SANDBOX", "1")
    monkeypatch.setenv("PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT", str(tmp_path / "scratch"))
    requests: list[dict] = []
    held, release = threading.Event(), threading.Event()

    def handle_model(req: dict):
        # The attempt's one turn, its model request held when the cancel arrives.
        requests.append(req)
        if tool_round:
            if len(requests) == 1:
                return _tool_calls_reply("r1", [("search", "call_tool", {
                    "alias": "search_skills", "arguments": {"query": "deploy"},
                })], content="Checking.")
            return _text_reply("r2", "Finished.")
        held.set()
        release.wait(30)
        return _text_reply("r1", "Too late.")

    server, url = _start_model_server(handle_model)
    manager, database = _manager_root()
    try:
        LLMEndpointRepository().upsert(
            provider="openai", model_id="coder", wire_shape="openai_completion", base_url=url, auth_kind="api_key_ref", credential_ref="FIXTURE_KEY",
            thinking_levels_blob=["off"], default_thinking_level="off", capabilities_blob=DECLARATION,
        )
        RuntimeSettingRepository().set_active_llm_endpoint_id("openai-coder")
        EncryptedFileSecretStore(manager / "secrets.json").set_secret(SecretRef("FIXTURE_KEY"), "the managers key")
        repo = tmp_path / "repo"
        repo.mkdir()
        # The attempt's pack: its instruction is what the role is asked first.
        pack = sandbox.with_bunshin_sandbox_metadata(
            manager,
            BunshinInvocationPack(invocation_id="inv-1", goal="ship it", instruction="Do the thing.", workspace={"repo_path": str(repo)}),
            run_id="run-1",
        )
        attempt = NativeRoleAttempt.start(
            runtime_root=manager, invocation_id="inv-1", run_id="run-1", pack=pack, model=issue_role_model(manager, pack.metadata),
            native_binary=_build() / "pal-native", manager_database=manager / "pal.sqlite3", python=Path(sys.executable), language_paths=_language_paths(),
            tool_providers=("pal.plugins_builtin.skill.native_tools",) if tool_round else (),
        )
        published: list[dict] = []
        processes = WorkerProcesses()
        execution = _stage_execution(published, processes)
        publication = SimpleNamespace(argv=list(attempt.argv), env=dict(attempt.env), pack=pack, native=attempt)

        async def scenario() -> Any:
            running = asyncio.create_task(
                execution.execute(_STAGE_COMMAND, _STAGE_ADMISSION, publication, SimpleNamespace(role="implementation", run_id="run-1")),
            )
            if tool_round:
                return await asyncio.wait_for(running, timeout=15)
            while not held.is_set() and not running.done():
                await asyncio.sleep(0.05)
            # The stage ending before its model was asked for is the stage's own answer: surface it.
            if running.done():
                release.set()
                return await running
            # The Manager's own control path, by run id, while the attempt's turn is in flight.
            assert await processes.send_control("run-1", {"type": "cancel", "reason": "the workflow was paused"}) is True
            release.set()
            return await running

        exited = asyncio.run(scenario())
    finally:
        database.close()
        server.shutdown()
        server.server_close()
        shutil.rmtree(manager)

    assert exited.worker_error == "" and exited.owner.returncode == 0
    if tool_round:
        assert len(requests) == 2
        assert [e["event_kind"] for e in published] == ["progress", "progress", "terminal"]
        assert published == exited.events
        assert published[-1]["payload"]["summary"] == "Finished."
        assert processes.materialized_count == 0 and attempt.entry.closing
        return
    assert [(event["event_kind"], event["payload"].get("status")) for event in exited.events] == [("terminal", "killed")], exited.events
    assert {event["_attempt_id"] for event in exited.events} == {"attempt-a"}
    stopped = exited.events[-1]["payload"]
    assert (stopped["reason"], stopped["cooperative_cancel"], stopped["summary"]) == ("the workflow was paused", True, "the workflow was paused")
    # The binding is the pack's, as the worker's reporter writes it; the cancel carried no workflow of its own.
    assert (exited.events[-1]["workflow_id"], exited.events[-1]["bunshin_profile"], exited.events[-1]["invocation_id"]) == ("", "generic", "inv-1")
    assert "workflow_id" not in stopped
    # The event was published as it arrived, and nothing else was.
    assert published == exited.events
    # What the role was asked first is the pack's instruction, with the resident's own instructions behind it.
    first_request = _message_texts(requests[0])
    assert "Do the thing." in first_request and len(requests) == 1
    # The registry let the attempt go, and the entry is stopped.
    assert processes.materialized_count == 0 and attempt.entry.closing is True


def test_a_native_resident_that_does_not_start_is_the_attempts_worker_error():
    """A line that answers anything but `ready` is reported, not read as a turn."""
    import asyncio

    published: list[dict] = []
    processes = SimpleNamespace(register=lambda owner: None, unregister=lambda owner, **_: None)
    execution = _stage_execution(published, processes)
    native = SimpleNamespace(driver=SimpleNamespace(cancel=None, close=None), close=lambda: None)
    publication = SimpleNamespace(
        argv=[sys.executable, "-c", "import json; print(json.dumps({'event': 'error', 'stage': 'x', 'code': 1})); raise SystemExit(1)"],
        env={**os.environ}, pack=BunshinInvocationPack(invocation_id="inv-1", goal="g"), native=native,
    )
    exited = asyncio.run(execution.execute(_STAGE_COMMAND, _STAGE_ADMISSION, publication, SimpleNamespace(role="implementation", run_id="run-1")))
    assert exited.events == [] and published == [] and exited.owner.returncode == 1
    assert "the role resident did not start: " in exited.worker_error and "'stage': 'x'" in exited.worker_error


def test_the_native_role_harness_is_the_sole_builtin_harness_for_every_role(monkeypatch):
    from pal.bunshin.harnesses import (
        HARNESS_LAUNCH_PAL_SANDBOX,
        NATIVE_EXECUTABLE_ENV,
        NATIVE_ROLE_HARNESS_ID,
        builtin_harness_generation,
        native_role_harness_spec,
    )

    monkeypatch.delenv(NATIVE_EXECUTABLE_ENV, raising=False)
    spec = native_role_harness_spec()
    assert spec.harness_id == NATIVE_ROLE_HARNESS_ID and spec.launch_kind == HARNESS_LAUNCH_PAL_SANDBOX
    assert Path(spec.worker_argv[0]).is_absolute() and spec.worker_argv[1] == "dialogue-configured-socket"
    assert spec.config == {
        "tool_providers": [
            "pal.execution.native_tools",
            "pal.plugins_builtin.skill.native_tools",
            "pal.bunshin.native_tools",
        ]
    }
    assert native_role_harness_spec() == spec
    generation = builtin_harness_generation()
    assert [item.harness_id for item in generation.specs] == [NATIVE_ROLE_HARNESS_ID]
    assert {generation.select(role).harness_id for role in spec.supported_roles} == {NATIVE_ROLE_HARNESS_ID}

    override = Path("/tmp/custom-pal-native")
    monkeypatch.setenv(NATIVE_EXECUTABLE_ENV, str(override))
    assert native_role_harness_spec().worker_argv[0] == str(override)
    assert builtin_harness_generation().select("implementation").worker_argv[0] == str(override)
    assert native_role_harness_spec(executable=Path("/tmp/arg-pal-native")).worker_argv[0] == "/tmp/arg-pal-native"


@pytest.mark.parametrize("receipt", ["missing", "error", "wrong_id", "ack"])
def test_role_close_requires_its_own_receipt(receipt):
    import asyncio
    from pal.bunshin.native_role import NativeRoleDriver

    def turn(text, *, request_id, timeout_seconds):
        assert text == "/quit"
        if receipt == "missing":
            raise EOFError()
        return [{"type": "error" if receipt == "error" else "done",
                 "request_id": "wrong" if receipt == "wrong_id" else request_id,
                 "finish_reason": "stop"}]

    driver = NativeRoleDriver(SimpleNamespace(turn=turn), IDENTITY)
    error = asyncio.run(driver.close())
    assert (error == "") == (receipt == "ack")
    if error:
        assert "/quit" in error


def test_acknowledged_quit_cannot_hold_the_attempt_forever(monkeypatch):
    import asyncio
    from pal.bunshin.semantic_orchestration import attempt_worker_execution as stage

    published = []
    processes = SimpleNamespace(register=lambda owner: None, unregister=lambda owner, **_: None)
    execution = _stage_execution(published, processes)
    original = stage.WorkerProcessOwner

    def short_wait(**kwargs):
        return original(**{**kwargs, "reap_timeout_seconds": 1.0})

    monkeypatch.setattr(stage, "WorkerProcessOwner", short_wait)
    monkeypatch.setattr(stage, "invocation_text", lambda pack: "test")

    async def events(*args, **kwargs):
        yield {"event_kind": "terminal", "payload": {"status": "completed"}}

    async def close():
        return ""

    native = SimpleNamespace(driver=SimpleNamespace(cancel=None, events=events, close=close),
                             request_id="test", close=lambda: None)
    publication = SimpleNamespace(
        argv=[sys.executable, "-c", """import time
print('{"event":"ready"}', flush=True)
time.sleep(30)"""],
        env={**os.environ}, pack=BunshinInvocationPack(invocation_id="inv-1", goal="g"), native=native,
    )

    async def run():
        async with asyncio.timeout(8):
            return await execution.execute(_STAGE_COMMAND, _STAGE_ADMISSION, publication,
                                           SimpleNamespace(role="implementation", run_id="run-1"))

    exited = asyncio.run(run())
    assert "did not exit" in exited.worker_error
    assert exited.owner.process_group_reaped and exited.owner.resources_released
    assert len(published) == 1
