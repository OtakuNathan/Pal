"""Plugin management through the installed resident and an offline model."""
import json
from pathlib import Path
import tempfile

import pytest

from pal.execution import native_tool_facet as facet
from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import installed_services


@pytest.mark.parametrize("guard", ["resident", "role", "assignment"])
def test_management_declaration_requires_resident(tmp_path, monkeypatch, guard):
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": ["pal.plugins.native_tools"]}))
    monkeypatch.delenv("PAL_BUNSHIN_ROLE_ASSIGNMENT_TOKEN", raising=False)
    if guard == "role":
        (tmp_path / "role_pack.json").write_text("{}")
    if guard == "assignment":
        monkeypatch.setenv("PAL_BUNSHIN_ROLE_ASSIGNMENT_TOKEN", "fixture")
    root = str(tmp_path)
    try:
        assert facet.open_tool_facet(root) == int(guard != "resident")
        if guard == "resident":
            manifest = json.loads(facet.describe_tool_facet(root))
            assert manifest["manageable"] == []
            tool, = manifest["tools"]
            assert tool["resident_management"] and tool["mode"] == "indirect"
            assert tool["alias"] == "manage_plugin" and tool["canonical"] == "op_plugin_mgmt_manage"
            assert not json.loads(facet.stage_tool_generation(root, 1, 2, "pal.plugins.native_tools", False))["ok"]
    finally:
        assert facet.close_tool_facet(root) == 0


def test_installed_management_preserves_or_replaces_the_live_instance():
    requests = []

    def manage(operation, name="checklist"):
        return "call_tool", {"alias": "manage_plugin", "arguments": {"name": name, "operation": operation}}

    read = "call_tool", {"name": "read_checklist", "args": {}}
    steps = [
        ("upsert_checklist", {"plan": [{"step": "keep this item"}]}),
        manage("attach"), read, manage("reload"), read, manage("detach"), read,
        manage("attach"), read, manage("detach", "memory"), read,
    ]

    def respond(req):
        n = len(requests)
        requests.append(req)
        if n < len(steps):
            name, args = steps[n]
            return _tool_calls_reply(f"step{n}", [(f"call{n}", name, args)])
        return _text_reply(f"done{n}", "Checked.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, "checklist", management=True):
                for turn in range(4):
                    frames = _send_socket_turn(root / "pal.sock", "Check tools.", f"check-{turn}")
                    if len(requests) > len(steps):
                        break
                assert "Checked." in "".join(f.get("text") or "" for f in frames), frames
        assert len(requests) == len(steps) + 1
        assert all(req["tools"] == requests[0]["tools"] for req in requests)
        assert "manage_plugin" not in {t["function"]["name"] for t in requests[0]["tools"]}
        results = [_message_texts({"messages": [next(m for m in req["messages"] if m.get("tool_call_id") == f"call{i}")]})
                   for i, req in enumerate(requests[1:])]
        assert '"generation":1' in results[1] and "keep this item" in results[2], results
        assert '"generation":3' in results[3] and "No active checklist." in results[4], results
        assert '"attached":false' in results[5] and "No active checklist." not in results[6], results
        assert '"generation":5' in results[7] and "No active checklist." in results[8], results
        assert "No independently manageable" in results[9] and "No active checklist." in results[10], results
    finally:
        server.shutdown()
        server.server_close()
