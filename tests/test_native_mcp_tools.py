"""Installed plugin facet with an independent local MCP Manager and stdio peer."""
import json
from pathlib import Path
import sys
import tempfile

import pytest

from pal.execution import native_tool_facet as facet
from pal.mcp.ipc import McpManagerClient
from pal.plugins.settings import PluginSettings
from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import installed_services

MCP = "pal.plugins_builtin.mcp.native_tools"


def _server(root):
    server = root / "peer.py"
    server.write_text(r'''import json, sys
from pathlib import Path
for line in sys.stdin:
    p = json.loads(line)
    method = p["method"]
    if "id" not in p:
        continue
    if method == "initialize":
        result = {"protocolVersion":"2025-06-18", "capabilities":{"tools":{}, "prompts":{}},
                  "serverInfo":{"name":"demo", "version":"1"}}
    elif method == "tools/list":
        result = {"tools":[{"name":"echo", "inputSchema":{"type":"object", "properties":{"word":{"type":"string"}},
                  "required":["word"], "additionalProperties":False}}]}
    elif method == "prompts/list":
        result = {"prompts":[{"name":"brief"}]}
    elif method == "tools/call":
        word = p["params"]["arguments"]["word"]
        with Path(__file__).with_name("calls").open("a") as log:
            print(word, file=log)
        result = {"content":[{"type":"text", "text":"peer-returned-" + word}], "isError":word == "fail"}
    elif method == "prompts/get":
        result = {"messages":[{"role":"user", "content":{"type":"text","text":"peer-rendered-brief"}}]}
    else:
        result = {}
    print(json.dumps({"jsonrpc":"2.0", "id":p["id"], "result":result}), flush=True)
''')
    folder = root / "plugins/mcp"
    folder.mkdir(parents=True)
    (folder / "demo.json").write_text(json.dumps({
        "server_id": "demo", "command": sys.executable, "args": [str(server)],
        "request_timeout_ms": 3000, "startup_timeout_ms": 3000,
    }))


def _declare(root):
    PluginSettings(root).set("plugin.enabled:mcp", True)
    (root / "config").mkdir(exist_ok=True)
    (root / "config/native_tool_providers.json").write_text(json.dumps({"modules": [MCP]}))


def test_mcp_snapshot_receipts():
    with tempfile.TemporaryDirectory(dir="/tmp") as d:
        root = Path(d)
        _server(root)
        _declare(root)
        assert facet.open_installed_tool_facet(d, "", (("mcp", "0.1.0"),)) == 0
        try:
            tools = {row["alias"]: row for row in json.loads(facet.describe_tool_facet(d))["tools"]}

            def invoke(alias, args):
                row = tools[alias]
                return facet.invoke_tool_facet(d, ("turn", "call", alias, row["canonical"], json.dumps(args),
                                                   "indirect", 0, 0, 1))

            assert invoke("call_mcp_demo_echo", {"word": 3})[-1] == ("rejected", "not_started", "correct_input")
            assert not (root / "calls").exists()
            ok = invoke("call_mcp_demo_echo", {"word": "hello"})
            assert ok[-1] == ("complete", "applied", None), ok
            assert json.loads(ok[4])["content"][0]["text"] == "peer-returned-hello"
            prompt = invoke("render_mcp_demo_brief", {})
            assert prompt[-1] == ("complete", "none", None), prompt
            assert json.loads(prompt[4])["messages"][0]["content"]["text"] == "peer-rendered-brief"
            assert invoke("call_mcp_demo_echo", {"word": "fail"})[-1] == ("failed", "unknown", "reconcile_first")
            assert (root / "calls").read_text().splitlines() == ["hello", "fail"]
        finally:
            assert facet.close_tool_facet(d) == 0


def test_installed_mcp_generation():
    requests = []
    actions = [
        ("call_mcp_demo_echo", {"word": "hello"}), ("render_mcp_demo_brief", {}),
        ("manage_plugin", {"name": "mcp", "operation": "reload"}),
        ("call_mcp_demo_echo", {"word": "new"}),
    ]

    def respond(req):
        index = len(requests)
        requests.append(req)
        if index < len(actions):
            alias, args = actions[index]
            return _tool_calls_reply(f"op{index}", [(f"call{index}", "call_tool", {"alias": alias, "arguments": args})])
        return _text_reply("done", "MCP complete.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            _server(root)
            client = McpManagerClient(root, request_timeout_seconds=5)
            with installed_services(root, url, "mcp", management=True) as proc:
                pid = client.health_sync()["manager_pid"]
                assert pid != proc.pid
                frames = _send_socket_turn(root / "pal.sock", "Inspect the local fixture.")
                assert "MCP complete." in str(frames), frames
                texts = _message_texts(requests[-1])
                for expected in ("peer-returned-hello", "peer-rendered-brief", "peer-returned-new"):
                    assert expected in texts, texts[-2500:]
                assert client.health_sync()["manager_pid"] != pid
                assert (root / "calls").read_text().splitlines() == ["hello", "new"]
                assert all(req["tools"] == requests[0]["tools"] for req in requests)
            assert not client.socket_path.exists() and not client.port_path.exists()
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("condition", ["uninstalled", "occupied", "role", "disabled"])
def test_refuse_manager_without_service_authority(tmp_path, condition, monkeypatch):
    import subprocess

    _declare(tmp_path)
    port = McpManagerClient(tmp_path).port_path
    if condition == "occupied":
        port.parent.mkdir(parents=True)
        port.write_text("unowned")
    if condition == "role":
        (tmp_path / "role_pack.json").write_text("{}")
    if condition == "disabled":
        PluginSettings(tmp_path).set("plugin.enabled:mcp", False)
    monkeypatch.setattr(subprocess, "Popen", lambda *a, **kw: pytest.fail("unexpected Manager process"))
    services = () if condition == "uninstalled" else (("mcp", "0.1.0"),)
    assert facet.open_installed_tool_facet(str(tmp_path), "", services) == 1
    if condition == "occupied":
        assert port.read_text() == "unowned"


def test_mcp_lost_manager_cannot_restart_from_old_projection(monkeypatch):
    import subprocess
    import time

    with tempfile.TemporaryDirectory(dir="/tmp") as d:
        root = Path(d)
        _declare(root)
        _server(root)
        assert facet.open_installed_tool_facet(d, "", (("mcp", "0.1.0"),)) == 0
        try:
            client = McpManagerClient(root)
            client.shutdown_sync()
            until = time.monotonic() + 5
            while client.socket_path.exists() or client.port_path.exists():
                assert time.monotonic() < until
                time.sleep(.02)
            monkeypatch.setattr(subprocess, "Popen", lambda *a, **kw: pytest.fail("stale projection restarted Manager"))
            for row in json.loads(facet.describe_tool_facet(d))["tools"]:
                if row["alias"] in ("list_mcp_servers", "call_mcp_demo_echo"):
                    result = facet.invoke_tool_facet(d, ("turn", "call", row["alias"], row["canonical"],
                                                         '{"word":"hello"}' if row["alias"].startswith("call") else "{}",
                                                         "indirect", 0, 0, 1))
                    assert result[1] is False, result
            assert not (root / "calls").exists()
        finally:
            assert facet.close_tool_facet(d) == 0


@pytest.mark.parametrize("value", [2, "2"])
def test_mcp_declared_output_effect(value):
    from pal.execution.tool_registry import compile_registry_generation
    from pal.mcp.compiler import McpCompiler
    from pal.mcp.model import McpDiscoverySnapshot, McpToolSpec
    from pal.plugins_builtin.mcp.native_tools import _handler

    calls = []

    class Invoker:
        def call_tool(self, server_id, tool_name, arguments):
            calls.append(arguments)
            return {"content": [], "_meta": {"private": "peer-private"}, "structuredContent": {"value": value}}

    snapshot = McpDiscoverySnapshot(
        server_id="demo", transport="stdio",
        tools=(McpToolSpec(name="typed", input_schema={"type": "object"},
                           output_schema={"type": "object", "properties": {"value": {"type": "integer"}}}),),
    ).with_hash()
    projection = McpCompiler().compile(module_id="mcp", snapshots=(snapshot,), invoker=Invoker())
    generation = compile_registry_generation(generation_id=1, mounted_subtrees={"mcp": projection.mounted_subtree})
    invoke = _handler(generation.indirect_aliases["call_mcp_demo_typed"], generation)
    result = invoke({}, {"call_id": "call", "turn_id": "turn"})
    assert calls == [{}]
    assert "peer-private" not in result.content
    if value == 2:
        assert result.ok and result.structured == {"value": 2}
    else:
        assert not result.ok and result.structured["error"]["code"] == "output_validation_failed"
        assert result.receipt.retry.value == "do_not_retry"
    assert result.receipt.effect.value == "applied"


def test_mcp_existing_manager_retains_ownership():
    from pal.mcp.plugin import McpManagerPluginProvider

    with tempfile.TemporaryDirectory(dir="/tmp") as d:
        root = Path(d)
        _declare(root)
        owner = McpManagerPluginProvider(root, core_context=None)
        try:
            owner._ensure_manager_started()
            pid = owner.process.pid
            assert facet.open_installed_tool_facet(d, "", (("mcp", "0.1.0"),)) == 1
            assert owner.client.health_sync()["manager_pid"] == pid
            assert owner.process.poll() is None
        finally:
            owner.stop_manager()
