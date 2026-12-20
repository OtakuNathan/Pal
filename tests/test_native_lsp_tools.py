"""Service-only LSP attachment and installed resident round trips."""
from tests import native_facet_calls as fixture_calls
import json
import os
from pathlib import Path
import shutil
import sys
import subprocess
import tempfile

import pytest

from pal.execution import native_tool_facet as facet
from pal.lsp.ipc import LspManagerClient
from pal.lsp.plugin import LspManagerPluginProvider
from pal.plugins.settings import PluginSettings
from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import installed_services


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
    assert facet.open_installed_tool_facet(str(tmp_path), LSP if case == "collision" else "",
                                 () if case == "ordinary" else (("lsp", "0.1.0"),)) == 1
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
            assert facet.open_installed_tool_facet(d, "", (("lsp", "0.1.0"),)) == 1
            assert facet.open_tool_facet(d) == 0
            try:
                tools = json.loads(facet.describe_tool_facet(d))["tools"]
                assert len(tools) == 8
                assert not {"rescan_lsp_servers", "prepare_lsp_workspace"} & {item["alias"] for item in tools}
                assert facet.open_installed_tool_facet(d, "", (("lsp", "0.1.0"),)) == 1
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
        assert facet.open_installed_tool_facet(d, "", (("lsp", "0.1.0"),)) == 1
        client = LspManagerClient(root)
        assert not client.socket_path.exists() and not client.port_path.exists()
        _declare(root)
        assert facet.open_installed_tool_facet(d, "", (("lsp", "0.1.0"),)) == 0
        try:
            assert facet.lifecycle_tool_facet(d, 1, "turn", "endpoint", "socket", "{}", "scope") == 1
            tools = json.loads(facet.describe_tool_facet(d))["tools"]
            assert len(tools) == 10 and {x["mode"] for x in tools} == {"indirect"}
            tool = next(x for x in tools if x["alias"] == "rescan_lsp_servers")
            reply = fixture_calls.invoke_tool_facet(d, ("turn", "call", tool["alias"], tool["canonical"], "{}", "indirect", 0, 0, 1))
            assert reply[:3] == (True, True, "ok")
            assert reply[-1] == ("complete", "applied", None)
            other = dict(client.health_sync(), manager_pid=os.getpid(), status="ok", errors=[])
            # Patch the currently mounted generation, even after a prior reload.
            from pal.lsp.ipc import LspManagerClient as MountedClient
            monkeypatch.setattr(MountedClient, "rescan_sync", lambda self: other)
            reply = fixture_calls.invoke_tool_facet(d, ("turn", "other", tool["alias"], tool["canonical"], "{}", "indirect", 0, 0, 1))
            assert reply == ("handler_error", "builtin:lsp", "lsp: unconfirmed rescan")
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
        assert facet.open_installed_tool_facet(d, "", (("lsp", "0.1.0"),)) == 0
        try:
            tools = {x["alias"]: x["canonical"] for x in json.loads(facet.describe_tool_facet(d))["tools"]}

            def invoke(alias, call):
                return fixture_calls.invoke_tool_facet(d, ("turn", call, alias, tools[alias], "{}", "indirect", 0, 0, 1))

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
            with installed_services(root, url, "lsp") as proc:
                client = LspManagerClient(root / "sidecars/lsp", request_timeout_seconds=5)
                pid = client.health_sync()["manager_pid"]
                maps = Path(f"/proc/{proc.pid}/maps")
                if maps.is_file():
                    assert "libpython" not in maps.read_text()
                    parent = int(next(line.split()[1] for line in Path(f"/proc/{pid}/status").read_text().splitlines() if line.startswith("PPid:")))
                    assert parent != proc.pid and "/lib/pal-native/_pal_plugin_manager.so" in Path(f"/proc/{parent}/maps").read_text()
                    assert os.getpgid(pid) == pid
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


def test_lost_lsp_owner_cannot_respawn_from_a_tool(monkeypatch, tmp_path):
    from pal.plugins_builtin.lsp.native_tools import _ResidentLsp
    from pal.plugins_builtin.native_tool_support import NativeToolMountError

    provider = _ResidentLsp(tmp_path)
    provider.start_manager()
    try:
        process = provider.process
        assert process is not None
        provider.client.shutdown_sync()
        assert process.wait(timeout=10) == 0
        monkeypatch.setattr("pal.lsp.plugin.launch_manager", lambda *a, **kw: pytest.fail("stale LSP tool spawned a Manager"))
        with pytest.raises(NativeToolMountError, match="Manager exited"):
            provider._ensure_manager_started()
        assert not provider.client.socket_path.exists()
    finally:
        if provider.process is not None:
            provider.stop_manager()
