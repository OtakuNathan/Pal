"""Public resident -> indirect Bunshin queries -> separately owned installed Manager."""
from __future__ import annotations

import json
import os
from pathlib import Path
import select
import signal
import sqlite3
import subprocess
import tempfile

import pytest

from pal.execution import native_tool_facet as facet
from pal.plugins.settings import PluginSettings
from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _read_ready_event, _send_socket_turn, _start_model_server,
    _text_reply, _tool_calls_reply,
)
from tests.isolated_demo.developer.test_native_bundle_deployment import _seed


def _declare(root):
    (root / "config").mkdir(exist_ok=True)
    (root / "config/native_tool_providers.json").write_text(
        json.dumps({"modules": ["pal.plugins_builtin.bunshin.native_tools"]})
    )


@pytest.mark.parametrize("case", ["disabled", "role", "removed", "incompatible", "missing"])
def test_public_discovery_cannot_start_a_manager(tmp_path, monkeypatch, case):
    from pal.bunshin.ipc import BunshinManagerClient

    _declare(tmp_path)
    PluginSettings(tmp_path).set("plugin.enabled:bunshin", case != "disabled")
    if case == "role":
        (tmp_path / "role_pack.json").write_text("{}")
    if case == "removed":
        (tmp_path / "packages/records").mkdir(parents=True)
        (tmp_path / "packages/records/plugin-bunshin.json").write_text('{"status":"uninstalling"}')
    probes = []

    def health(self):
        probes.append(self.runtime_root)
        if case == "missing":
            raise FileNotFoundError()
        return {"ok": True, "health_source": "bunshin_manager", "lifecycle_protocol": "plugin_raii.v1",
                "native_memory_checks": False, "llm_model_service": "native_role_v1"}

    monkeypatch.setattr(BunshinManagerClient, "health_sync", health)
    assert facet.open_tool_facet(str(tmp_path)) == 1
    assert probes == ([tmp_path] if case in {"incompatible", "missing"} else [])
    assert not (tmp_path / "data").exists()
    assert not json.loads(facet.describe_tool_facet(str(tmp_path)))["ok"]


_OWNER = """
from pathlib import Path
import sys
from pal.bunshin.capabilities import BunshinManagerProvider
from pal.bunshin.service import BunshinWorkflowService
root = Path(sys.argv[1])
owner = BunshinManagerProvider(root, native_model_service=True)
try:
    health = owner.attach_manager()
    service = BunshinWorkflowService(root)
    for actor, title in (("pal", "Quartz"), ("other", "PrivateTask")):
        service.create_task(dict(title=title, objective="Observe weather", profile="software_engineering.v2_coder",
                                 workspace={"kind":"new_project","project_name":title}, actor=actor, source_channel="local"))
    print(Path(sys.modules["pal"].__file__).parents[1], flush=True)
    sys.stdin.readline()
    assert owner.client.health_sync()["manager_pid"] == health["manager_pid"]
finally:
    owner.detach_manager()
"""


def test_installed_resident_borrows_bunshin_queries_without_replacing_manager():
    location = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not location:
        pytest.skip("requires an isolated installation")
    prefix = Path(location).absolute()
    python = prefix / "bin/python"
    env = dict(os.environ, PAL_SYNTHETIC_HOST_KEY="private-fixture-key", NO_PROXY="127.0.0.1,localhost")
    for name in ("PYTHONPATH", "PYTHONHOME", "PAL_NATIVE_LIVE_DIR", "PAL_NATIVE_MODEL_BUILD"):
        env.pop(name, None)
    calls = [
        ("read_bunshin_catalog", {"kind": "families"}),
        ("search_bunshin_tasks", {}),
        ("read_bunshin_task_status", {"task": "Quartz"}),
        ("read_bunshin_task_result", {"task": "Quartz"}),
    ]
    requests = []

    def respond(req):
        index = len(requests)
        requests.append(req)
        if index >= len(calls):
            return _text_reply("final", "Queries complete.")
        alias, args = calls[index]
        return _tool_calls_reply(f"round-{index}", [(f"query-{index}", "call_tool", {"alias": alias, "arguments": args})])

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            db = _seed(root, url)
            with sqlite3.connect(db) as conn:
                conn.execute("DELETE FROM channel_endpoints")
                conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                             ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                              "{}", "{}", "created", "original", None))
            _declare(root)
            owner = subprocess.Popen([python, "-I", "-c", _OWNER, root], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, env=env, text=True, cwd=root)
            try:
                assert select.select([owner.stdout], [], [], 30)[0]
                site = Path(owner.stdout.readline().strip())
                assert site.is_relative_to(prefix)
                cmd = [prefix / "bin/pal-native", "dialogue-configured-socket", "--runtime-root", root,
                       "--installed-language-python", python, "--installed-language-path", site, "--enable-tools"]
                proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env, cwd=root)
                try:
                    _read_ready_event(proc)
                    frames = _send_socket_turn(root / "pal.sock", "Check my background task.")
                    assert "Queries complete." in "".join(f.get("text") or "" for f in frames), frames
                finally:
                    proc.send_signal(signal.SIGINT)
                    out, err = proc.communicate(timeout=25)
                assert proc.returncode == 0, (out, err)
            finally:
                owner.communicate(input="done\n", timeout=30)
                assert owner.returncode == 0
            assert not (root / "data/bunshin/manager.sock").exists()
    finally:
        server.shutdown()
        server.server_close()
    assert len(requests) == 5
    for req in requests:
        assert [tool["function"]["name"] for tool in req["tools"]] == [
            "call_tool", "man_tool", "read_result_snapshot", "search_tools"]
        assert "PrivateTask" not in _message_texts(req)
    for req, title in zip(requests[1:], ("Bunshin catalog:", "Bunshin task search:", "bunshin task status:",
                                        "background task is not terminal:"), strict=True):
        text = _message_texts(req)
        assert title in text, text[-900:]
    assert '"title":"Quartz"' in _message_texts(requests[2])
    assert '"state":"ACTIVE"' in _message_texts(requests[3])
