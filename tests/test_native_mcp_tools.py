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
from tests.test_native_artifact_read_repository import native_module  # noqa: F401

MCP = "pal.plugins_builtin.mcp.native_tools"


def _server(root, *, artifacts=False):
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
        result = {"tools":[{"name":name, "inputSchema":{"type":"object", "properties":{"word":{"type":"string"}},
                  "required":["word"], "additionalProperties":False}} for name in ("echo", "copy")]}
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
        "artifact_inputs": {"echo": {"word": "base64"}, "copy": {"word": "data_url"}} if artifacts else {},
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


def test_mcp_scoped_artifacts_follow_binding_generation(native_module):
    artifact = "pal.plugins_builtin.artifact.native_tools"
    with tempfile.TemporaryDirectory(dir="/tmp") as d:
        root = Path(d)
        _server(root, artifacts=True)
        _declare(root)
        (root / "config/native_tool_providers.json").write_text(json.dumps({"modules": [MCP, artifact]}))
        source = root / "sample.txt"
        source.write_text("abc")
        assert facet.open_installed_tool_facet(d, "", (("mcp", "0.1.0"), ("artifact", "1.0.0"))) == 0
        try:
            assert facet.lifecycle_tool_facet(d, 1, "turn") == 0
            tools = {t["alias"]: t for t in json.loads(facet.describe_tool_facet(d))["tools"]}

            def invoke(generation, alias, args, turn="turn"):
                row = tools[alias]
                return facet.invoke_tool_generation(d, generation, (
                    turn, "call", alias, row["canonical"], json.dumps(args), row["mode"], 0, 0, 1,
                ))

            imported = invoke(1, "import_artifact", {"path": str(source)})
            assert imported[1], imported
            assert facet.settle_tool_delivery_facet(d, imported[11], 1) == 0
            assert facet.settle_tool_delivery_facet(d, imported[11], 3) == 0
            args = {"word": {"artifact_id": json.loads(imported[4])["artifact_id"]}}
            echo = "call_mcp_demo_echo"
            refused = ("rejected", "not_started", "correct_input")
            assert invoke(1, echo, args, "inactive")[-1] == refused
            assert json.loads(facet.stage_tool_generation(d, 1, 2, artifact, False))["ok"]
            assert invoke(2, echo, args)[-1] == refused
            assert not (root / "calls").exists()
            assert invoke(1, echo, args)[1]
            assert invoke(2, echo, {"word": "literal"})[1]
            assert facet.release_tool_generation(d, 1) == 0
            assert json.loads(facet.stage_tool_generation(d, 2, 3, artifact, True))["ok"]
            assert invoke(2, echo, args)[-1] == refused
            assert invoke(3, echo, args)[1]
            assert invoke(3, "call_mcp_demo_copy", args)[1]
            assert (root / "calls").read_text().splitlines() == [
                "YWJj", "literal", "YWJj", "data:text/plain;base64,YWJj",
            ]
        finally:
            assert facet.close_tool_facet(d) == 0


def test_installed_mcp_uses_artifact_after_manager_reload():
    import re

    with tempfile.TemporaryDirectory(dir="/tmp") as d:
        root = Path(d)
        _server(root, artifacts=True)
        source = root / "sample.txt"
        source.write_text("abc")
        requests = []

        def respond(req):
            requests.append(req)
            index = len(requests)
            if index == 1:
                alias, args = "import_artifact", {"path": str(source)}
            elif index == 2:
                alias, args = "manage_plugin", {"name": "mcp", "operation": "reload"}
            elif index == 3:
                match = re.search(r"\bart_[0-9a-f]{16}\b", _message_texts(req))
                if not match:
                    return _text_reply("missing", "Missing artifact.")
                alias, args = "call_mcp_demo_echo", {"word": {"artifact_id": match.group()}}
            else:
                return _text_reply("done", "Artifact complete.")
            return _tool_calls_reply(f"op{index}", [(f"call{index}", "call_tool", {"alias": alias, "arguments": args})])

        server, url = _start_model_server(respond)
        try:
            client = McpManagerClient(root, request_timeout_seconds=5)
            with installed_services(root, url, "artifact", "mcp", management=True):
                pid = client.health_sync()["manager_pid"]
                frames = _send_socket_turn(root / "pal.sock", "Process the local fixture.")
                assert "Artifact complete." in str(frames), (frames, _message_texts(requests[-1])[-1800:])
                assert client.health_sync()["manager_pid"] != pid
                texts = _message_texts(requests[-1])
                assert "peer-returned-YWJj" in texts, texts[-1800:]
                assert (root / "calls").read_text().splitlines() == ["YWJj"]
                assert all(req["tools"] == requests[0]["tools"] for req in requests)
        finally:
            server.shutdown()
            server.server_close()
