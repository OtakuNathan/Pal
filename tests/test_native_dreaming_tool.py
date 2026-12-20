"""Model-initiated Memory operations through a disposable installed CLI."""
import json
from pathlib import Path
import sqlite3
import time

from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.native_service_fixture import installed_services
from tests.test_native_dreaming_controls import ORACLE
from tests.test_native_plugin_management import plugin_inspector  # noqa: F401

NAME = "manage_memory_dreaming"


def record(invoke, **arguments):
    text = invoke(NAME, **arguments)
    assert text.startswith("Dreaming:\n"), text
    return json.loads(text.split("\n", 1)[1])


def test_dreaming_tool_current_grant_and_configuration(plugin_inspector):
    root, url, invoke, requests = plugin_inspector
    with installed_services(root, url, "dreaming", memory=True, management=True, public_cli=True):
        status, missing, config = _legacy(root, ORACLE, {})
        assert record(invoke) == status
        assert record(invoke, operation="report", run_id="missing") == missing
        assert record(invoke, operation="config", dry_run=True, run_id="/reset") == config
        refused = invoke(NAME, operation="resume", run_id="missing")
        assert "run_not_found" in refused and "not_started" in refused and "correct_input" in refused
        assert 'manage_memory_dreaming(operation="status")' in refused
        assert refused.count("Tool result metadata:") == 1
        for args in ({"operation": "scheduled"}, {"dry_run": 1}, {"preview_id": "escape"},
                     {"operation": "configure"}, {"operation": "/reset"}, {"run_id": 123}, {"slot": 1}):
            assert "invalid_arguments" in invoke(NAME, **args)
        for changes in ({"endpoint_id": "missing"}, {"retention_days": 1}):
            assert "Invalid dreaming configuration" in invoke(NAME, operation="configure", config=changes)
        assert record(invoke, operation="config") == config
        changes = {"endpoint_id": "fixture-offline", "neighbors": 9}
        assert record(invoke, operation="configure", config=changes)["current_configuration"] == config | changes
        assert record(invoke, operation="enable")["scheduler_ready"]
        assert record(invoke, operation="disable")["next_due"] is None
        with sqlite3.connect(root / "memory/archive.sqlite3") as db:
            assert db.execute("SELECT count(*) FROM dreaming_runs").fetchone() == (0,)
        invoke("manage_plugin", name="dreaming", operation="detach")
        assert "unavailable" in invoke(NAME)
        invoke("manage_plugin", name="dreaming", operation="attach")
        assert record(invoke, operation="config") == config | changes
        assert all(req.get("tools") == requests[0].get("tools") for req in requests)


def test_dreaming_tool_preview_and_manual_run(plugin_inspector):
    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "dreaming", memory=True, public_cli=True):
        preview = record(invoke, operation="start", dry_run=True)
        target = Path(preview["dry_run_root"])
        assert target.parent == root / "memory/dry_runs" and preview["status"] == "started"
        report = target / "memory/report.json"
        for _ in range(200):
            if report.exists():
                break
            time.sleep(.05)
        assert json.loads(report.read_text())["dry_run"] is True
        with sqlite3.connect(root / "memory/archive.sqlite3") as db:
            assert db.execute("SELECT count(*) FROM dreaming_runs").fetchone() == (0,)
            launched = record(invoke, operation="start")
            assert launched["status"] == "started"
            for _ in range(200):
                row = db.execute("SELECT status FROM dreaming_runs WHERE run_id=?", (launched["run_id"],)).fetchone()
                if row in (("completed",), ("failed",)):
                    break
                time.sleep(.05)
            assert row == ("completed",)
        assert record(invoke, operation="report", run_id=launched["run_id"])["status"] == "completed"
        assert record(invoke, operation="resume")["status"] == "completed"


def test_dreaming_tool_isolates_preview_from_calling_turn(tmp_path):
    from tests.isolated_demo.developer.test_native_active_tools import (
        _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
    )
    from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED
    from tests.test_native_dreaming_controls import _merge_reply

    ordinary, isolated = [], []

    def respond(request):
        if request.get("tools"):
            ordinary.append(request)
            if len(ordinary) == 1:
                args = {"name": NAME, "args": {"operation": "start", "dry_run": True}}
                return _tool_calls_reply("preview-tool", [("call-preview", "call_tool", args)])
            return _text_reply("answer", "Preview accepted.")
        isolated.append(request)
        return _merge_reply(request, len(isolated))

    def seed(root, db):
        db.execute("UPDATE llm_endpoints SET max_output_tokens=16384")
        _legacy(root, SEED.replace("['first','second']", "['apis','interfaces']").replace(
            "search_text=name", "search_text='explicit API interfaces', topics=['API']"), {})

    server, url = _start_model_server(respond)
    try:
        root = tmp_path / "r"
        root.mkdir(mode=0o700)
        with installed_services(root, url, "dreaming", memory=True, public_cli=True, channel_fixture=seed):
            frames = _send_socket_turn(root / "pal.sock", "Private conversation sentinel.", "preview")
            assert "Preview accepted." in str(frames), frames
            assert len(ordinary) == 2
            msg, = [m for m in ordinary[1]["messages"] if m.get("tool_call_id") == "call-preview"]
            text = _message_texts({"messages": [msg]})
            assert text.startswith("Dreaming:\n"), text
            started = json.loads(text.split("\n", 1)[1])
            assert started["status"] == "started"
            target = Path(started["dry_run_root"]) / "memory/report.json"
            for _ in range(200):
                if target.exists():
                    break
                time.sleep(.05)
            assert target.exists(), (len(isolated), list(target.parent.glob("*")))
            assert json.loads(target.read_text())["report"]["merged_groups"] == 1
            assert len(isolated) == 2 and "Private conversation sentinel" not in str(isolated)
            assert "Prefer explicit APIs" not in str(ordinary)
    finally:
        server.shutdown()
        server.server_close()
