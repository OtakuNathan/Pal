"""Service-only LSP attachment and installed resident round trips."""
import json
import os
from pathlib import Path
import shutil
import signal
import sys
import sqlite3
import subprocess
import tempfile

import pytest

from pal.execution import native_tool_facet as facet
from pal.lsp.ipc import LspManagerClient
from pal.lsp.plugin import LspManagerPluginProvider
from pal.plugins.settings import PluginSettings
from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _read_ready_event, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.isolated_demo.developer.test_native_bundle_deployment import _seed


LSP = "pal.plugins_builtin.lsp.native_tools"


def _declare(root, *extra):
    (root / "config").mkdir(exist_ok=True)
    (root / "config/native_tool_providers.json").write_text(json.dumps({"modules": [LSP, *extra]}))


@pytest.mark.parametrize("case", ["disabled", "role", "duplicate", "ordinary", "collision", "occupied"])
def test_refuses_unauthorized_start(tmp_path, case, monkeypatch):
    _declare(tmp_path, *([" " + LSP] if case == "duplicate" else []))
    PluginSettings(tmp_path).set("plugin.enabled:lsp", case != "disabled")
    if case == "role":
        (tmp_path / "role_pack.json").write_text("{}")
    port = LspManagerClient(tmp_path).port_path
    if case == "occupied":
        port.parent.mkdir(parents=True)
        port.write_text("unowned")
    monkeypatch.setattr(subprocess, "Popen", lambda *a, **kw: pytest.fail("started a Manager"))
    assert facet.open_tool_facet(str(tmp_path), LSP if case == "collision" else "",
                                 () if case == "ordinary" else (LSP,)) == 1
    if case == "occupied":
        assert port.read_text() == "unowned"


def test_borrower_cannot_replace_or_stop_another_manager():
    with tempfile.TemporaryDirectory(dir="/tmp") as d:
        root = Path(d)
        PluginSettings(root).set("plugin.enabled:lsp", True)
        _declare(root)
        host = LspManagerPluginProvider(root)
        host.start_manager()
        try:
            pid = host.client.health_sync()["manager_pid"]
            assert facet.open_tool_facet(d, "", (LSP,)) == 1
            assert facet.open_tool_facet(d) == 0
            try:
                tools = json.loads(facet.describe_tool_facet(d))["tools"]
                assert len(tools) == 8
                assert not {"rescan_lsp_servers", "prepare_lsp_workspace"} & {item["alias"] for item in tools}
                assert facet.open_tool_facet(d, "", (LSP,)) == 1
            finally:
                assert facet.close_tool_facet(d) == 0
            assert host.client.health_sync()["manager_pid"] == pid
        finally:
            host.stop_manager()


def test_service_owner_is_not_a_delivery_reader(monkeypatch):
    with tempfile.TemporaryDirectory(dir="/tmp") as d:
        root = Path(d)
        PluginSettings(root).set("plugin.enabled:lsp", True)
        _declare(root, "absent_after_lsp")
        assert facet.open_tool_facet(d, "", (LSP,)) == 1
        client = LspManagerClient(root)
        assert not client.socket_path.exists() and not client.port_path.exists()
        _declare(root)
        assert facet.open_tool_facet(d, "", (LSP,)) == 0
        try:
            assert facet.lifecycle_tool_facet(d, 1, "turn", "endpoint", "socket", "{}", "scope") == 1
            tools = json.loads(facet.describe_tool_facet(d))["tools"]
            assert len(tools) == 10 and {x["mode"] for x in tools} == {"indirect"}
            tool = next(x for x in tools if x["alias"] == "rescan_lsp_servers")
            reply = facet.invoke_tool_facet(d, ("turn", "call", tool["alias"], tool["canonical"], "{}", "indirect", 0, 0, 1))
            assert reply[:3] == (True, True, "ok")
            assert reply[-1] == ("complete", "applied", None)
            other = dict(client.health_sync(), manager_pid=os.getpid(), status="ok", errors=[])
            monkeypatch.setattr(LspManagerClient, "rescan_sync", lambda self: other)
            reply = facet.invoke_tool_facet(d, ("turn", "other", tool["alias"], tool["canonical"], "{}", "indirect", 0, 0, 1))
            assert reply[:3] == (True, False, "error")
            assert reply[-1] == ("failed", "unknown", "reconcile_first")
        finally:
            assert facet.close_tool_facet(d) == 0
        assert not client.socket_path.exists() and not client.port_path.exists()


def test_bad_server_config_does_not_disable_the_resident():
    with tempfile.TemporaryDirectory(dir="/tmp") as d:
        root = Path(d)
        PluginSettings(root).set("plugin.enabled:lsp", True)
        _declare(root)
        bad = root / "plugins/lsp/servers/invalid.toml"
        bad.parent.mkdir(parents=True)
        bad.write_text("[")
        assert facet.open_tool_facet(d, "", (LSP,)) == 0
        try:
            tools = {x["alias"]: x["canonical"] for x in json.loads(facet.describe_tool_facet(d))["tools"]}

            def invoke(alias, call):
                return facet.invoke_tool_facet(d, ("turn", call, alias, tools[alias], "{}", "indirect", 0, 0, 1))

            observed = invoke("inspect_lsp_status", "status")
            assert "TOMLDecodeError" in observed[3]
            assert observed[:3] == (True, True, "ok")
            failed = invoke("rescan_lsp_servers", "bad")
            assert failed[:3] == (True, False, "error")
            assert failed[-1] == ("failed", "unknown", "reconcile_first")
            bad.unlink()
            assert invoke("rescan_lsp_servers", "fixed")[-1] == ("complete", "applied", None)
        finally:
            assert facet.close_tool_facet(d) == 0


@pytest.mark.parametrize("workspace", [False, True], ids=["status", "clangd"])
def test_installed_lsp_resident(workspace):
    if workspace and (sys.platform != "linux" or not shutil.which("clangd")):
        pytest.skip("requires Linux procfs and clangd for child lifetime checks")
    location = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not location:
        pytest.skip("requires an isolated installation")
    prefix = Path(location).absolute()
    python = prefix / "bin/python"
    site = Path(subprocess.check_output(
        [python, "-I", "-c", "import pal, pathlib; print(pathlib.Path(pal.__file__).parents[1])"], text=True,
    ).strip())
    assert site.is_relative_to(prefix)
    env = {k: v for k, v in os.environ.items() if not k.startswith("PAL_NATIVE_") and k not in {"PYTHONPATH", "PYTHONHOME"}}
    env.update(PAL_SYNTHETIC_HOST_KEY="private-fixture-key", NO_PROXY="127.0.0.1,localhost")
    requests = []
    actions = [("inspect_lsp_status", {}), ("rescan_lsp_servers", {})]

    def respond(req):
        requests.append(req)
        if len(requests) <= len(actions):
            alias, args = actions[len(requests) - 1]
            return _tool_calls_reply(alias, [(alias, "call_tool", {"alias": alias, "arguments": args})])
        return _text_reply("final", "LSP complete.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            if workspace:
                project = root / "project"
                project.mkdir()
                (project / "sample.cpp").write_text("int resident_fixture_symbol() { return 42; }\n")
                (project / "compile_commands.json").write_text(json.dumps([{
                    "directory": str(project), "file": "sample.cpp", "arguments": ["clang++", "-c", "sample.cpp"],
                }]))
                actions.extend([
                    ("prepare_lsp_workspace", {"workspace_root": str(project), "primary_language": "cpp"}),
                    ("list_lsp_document_symbols", {"workspace_root": str(project), "file": "sample.cpp"}),
                ])
            with sqlite3.connect(_seed(root, url)) as conn:
                conn.execute("UPDATE llm_endpoints SET context_window=65536")
                conn.execute("DELETE FROM channel_endpoints")
                conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                             ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                              "{}", "{}", "created", "original", None))
            _declare(root)
            manifest = root / "plugins/_builtin/lsp/plugin.toml"
            manifest.parent.mkdir(parents=True)
            manifest.write_bytes((site / "pal/plugins_builtin/lsp/plugin.toml").read_bytes())
            cmd = [prefix / "bin/pal-native", "run", "--runtime-root", root,
                   "--installed-language-python", python, "--installed-language-path", site]
            proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env, cwd=root)
            try:
                _read_ready_event(proc)
                client = LspManagerClient(root, request_timeout_seconds=5)
                pid = client.health_sync()["manager_pid"]
                assert pid != proc.pid
                frames = _send_socket_turn(root / "pal.sock", "Check and rescan LSP.")
                assert "LSP complete." in "".join(f.get("text") or "" for f in frames), frames
                health = client.health_sync()
                assert health["manager_pid"] == pid
                if workspace:
                    assert "resident_fixture_symbol" in _message_texts(requests[-1]), _message_texts(requests[-1])[-2500:]
                    assert health["attached_count"] == health["prepared_workspace_count"] == 1
                    manager = Path("/proc") / str(pid)
                    children = [Path("/proc") / child for f in (manager / "task").glob("*/children")
                                for child in f.read_text().split()]
                    clangd, = [child for child in children if (child / "exe").resolve().name == "clangd"]
            finally:
                proc.send_signal(signal.SIGINT)
                out, err = proc.communicate(timeout=25)
            assert proc.returncode == 0, (out, err)
            if workspace:
                assert not manager.exists() and not clangd.exists()
            assert not client.socket_path.exists() and not client.port_path.exists()
    finally:
        server.shutdown()
        server.server_close()
    assert len(requests) == len(actions) + 1
    assert "LSP host status:" in _message_texts(requests[1])
    assert "LSP rescan:" in _message_texts(requests[2])
    assert all(req["tools"] == requests[0]["tools"] for req in requests)
    assert not any("lsp" in t["function"]["name"] for t in requests[0]["tools"])
