"""A Bunshin role as a pal-native child process, driven over its channel socket."""
from __future__ import annotations

import json
from pathlib import Path
import sqlite3
import signal
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor

import pytest

from pal.bunshin.native_role import TERMINAL_FRAMES, NativeRoleProcess, RoleIdentity, role_command, role_events
from pal.foundation import PalV2Database
from pal.skill.contracts import SkillDescriptor
from pal.skill.models import SkillModel
from pal.skill.repository import SkillRepository
from tests.isolated_demo.developer.test_native_active_tools import _message_texts, _start_model_server, _text_reply, _tool_calls_reply
from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION, _build
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment


def _language_paths() -> tuple[Path, ...]:
    checkout = Path(__file__).resolve().parents[1]
    return (checkout / "src", checkout)


def _role_root(path: Path, url: str) -> tuple[Path, Path]:
    """A role's private runtime root: native storage, the model endpoint, its channel and its tools."""
    root = path / "role-root"
    root.mkdir(mode=0o700)
    completed = subprocess.run([str(_build() / "pal-native"), "init-storage", "--runtime-root", str(root)], capture_output=True, text=True, timeout=60)
    assert completed.returncode == 0, (completed.stdout, completed.stderr)
    database = root / "pal.sqlite3"
    with sqlite3.connect(database) as connection:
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
        json.dumps({"modules": ["pal.plugins_builtin.skill.native_tools"]}), encoding="utf-8",
    )
    return root, root / "role.sock"


def test_a_role_is_the_resident_graph_with_another_channel(tmp_path):
    state = {"round": 0}

    def handle_model(req: dict):
        state["round"] += 1
        text = _message_texts(req)
        if state["round"] == 1:
            names = [tool["function"]["name"] for tool in req.get("tools", [])]
            assert names == ["call_tool", "man_tool", "read_result_snapshot", "search_tools"], names
            return _tool_calls_reply("r1", [("r-search", "call_tool", {"alias": "search_skills", "arguments": {"query": "deploy"}})])
        state["searched"] = "Skill search:" in text and '"name":"deploy-checks"' in text
        return _text_reply("r2", "Role turn succeeded.")

    server, url = _start_model_server(handle_model)
    try:
        root, socket_path = _role_root(tmp_path, url)
        command = role_command(_build() / "pal-native", root, python=Path(sys.executable), language_paths=_language_paths(), socket_path=socket_path)
        role = NativeRoleProcess(command, environment=_edge_environment())
        ready = role.start()
        assert ready["event"] == "ready" and ready["channel_endpoint"] == "role" and ready["common_resident"] is True
        frames = role.submit("look up the deploy checks skill and use it", request_id="role-1")
        status, stderr = role.close()
        assert status == 0, stderr
        assert state == {"round": 2, "searched": True}
        assert frames[-1]["type"] in TERMINAL_FRAMES and frames[-1]["type"] != "error"
        text = "".join(frame.get("text", "") for frame in frames if isinstance(frame.get("text"), str))
        assert "Role turn succeeded." in text, frames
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


def test_cancel_stops_the_role_resident_and_other_controls_are_refused(tmp_path):
    release = threading.Event()

    def handle_model(req: dict):
        release.wait(15)
        return _text_reply("late", "too late")

    server, url = _start_model_server(handle_model)
    try:
        root, socket_path = _role_root(tmp_path, url)
        command = role_command(_build() / "pal-native", root, python=Path(sys.executable), language_paths=_language_paths(), socket_path=socket_path)
        role = NativeRoleProcess(command, environment=_edge_environment())
        role.start()
        with ThreadPoolExecutor(max_workers=1) as pool:
            submitting = pool.submit(role.submit, "take your time", request_id="role-1")
            time.sleep(1.0)
            with pytest.raises(RuntimeError, match="no path for control 'restart'"):
                role.control({"type": "restart"})
            assert role.control({"type": "cancel_requested", "payload": {"reason": "operator"}}) is True
            try:
                submitting.result(timeout=30)
            except Exception as error:  # noqa: BLE001 - the stopped resident may close the socket mid-frame
                assert not isinstance(error, AssertionError), error
        status, stderr = role.close()
        # Observed: interrupted while a model request is in flight, the resident ends
        # with the signal's own status, not the clean close an idle SIGINT gives.
        # The channel's interrupted completion is the path still to be wired.
        assert status == -signal.SIGINT, (status, stderr)
        assert stderr == ""
    finally:
        release.set()
        server.shutdown()
        server.server_close()
