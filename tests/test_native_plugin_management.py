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


@pytest.mark.parametrize("name,version", [
    ("bunshin", "0.1.0"), ("artifact", "1.0.0"), ("checklist", "1.0.0"), ("skill", "1.0.0"), ("web_search", "0.1.0"),
    ("web_fetch", "0.2.0"), ("lsp", "0.1.0"),
])
def test_disabled_startup_never_imports_the_provider(tmp_path, monkeypatch, name, version):
    from types import SimpleNamespace
    from scripts.render_native_tool_surfaces import surfaces

    (tmp_path / "config").mkdir()
    module = f"pal.plugins_builtin.{name}.native_tools"
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": [module]}))
    monkeypatch.setattr(facet, "importlib", SimpleNamespace(import_module=lambda _: pytest.fail("disabled plugin imported")))
    root = str(tmp_path)
    try:
        assert facet.open_installed_tool_facet(root, module if name == "bunshin" else "", ((name, version, False),)) == 0
        manifest = json.loads(facet.describe_tool_facet(root))
        assert manifest["manageable"] == [name]
        assert manifest["tools"] == []
        assert json.dumps(manifest["dormant"]) == json.dumps(dict(surfaces())[name])
    finally:
        assert facet.close_tool_facet(root) == 0


@pytest.mark.parametrize("reject", [None, "disable", "enable", "ignore", "rewrite"])
def test_preference_persistence_and_failure_receipts(reject):
    import sqlite3

    requests = []
    pending = []

    def respond(req):
        requests.append(req)
        n = len(requests)
        if pending:
            name, args = pending.pop()
            return _tool_calls_reply(f"reply{n}", [(f"id{n}", name, args)])
        return _text_reply(f"done{n}", "Checked.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)

            def invoke(name, args):
                n = len(requests) + 1
                pending.append((name, args))
                frames = _send_socket_turn(root / "pal.sock", f"Check operation {n}.", f"pref-{n}")
                assert "Checked." in "".join(f.get("text") or "" for f in frames), frames
                message = next(m for m in requests[-1]["messages"] if m.get("tool_call_id") == f"id{n}")
                return _message_texts({"messages": [message]})

            def manage(operation):
                return invoke("call_tool", {"alias": "manage_plugin", "arguments": {"name": "checklist", "operation": operation}})

            def read():
                return invoke("call_tool", {"alias": "read_checklist"})

            def saved():
                with sqlite3.connect(root / "pal.sqlite3") as conn:
                    return conn.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='plugin.enabled:checklist'").fetchone()

            with installed_services(root, url, "checklist", management=True):
                if reject:
                    with sqlite3.connect(root / "pal.sqlite3") as conn:
                        when = "AFTER" if reject == "rewrite" else "BEFORE"
                        effect = {
                            "ignore": "SELECT RAISE(IGNORE)",
                            "rewrite": "UPDATE pal_runtime_settings SET setting_value='true' WHERE setting_key=NEW.setting_key",
                        }.get(reject, "SELECT RAISE(ABORT, 'private diagnostic')")
                        value = "true" if reject == "enable" else "false"
                        conn.execute(f"""CREATE TRIGGER reject_pref {when} INSERT ON pal_runtime_settings
                            WHEN NEW.setting_key='plugin.enabled:checklist' AND NEW.setting_value='{value}'
                            BEGIN {effect}; END""")
                response = manage("disable")
                assert '"logical_unload_committed":true' in response and '"attached":false' in response, response
                if reject in {"disable", "ignore", "rewrite"}:
                    assert "preference write failed" in response and "private diagnostic" not in response, response
                    assert saved() is None
                    assert '"attached":true' in manage("attach")
                    return
                assert saved() == ("false",)
                assert "disabled" in manage("attach")
                assert "No active checklist." not in read()
            with installed_services(root, url, "checklist", management=True, restart=True):
                assert "No active checklist." not in read()
                assert "disabled" in manage("reload")
                response = manage("enable")
                if reject == "enable":
                    assert "preference write failed" in response and '"attached":true' in response, response
                    assert saved() == ("false",)
                    return
                assert '"enabled":true' in response and '"attached":true' in response, response
                assert saved() == ("true",)
                assert "No active checklist." in read()
                invoke("upsert_checklist", {"plan": [{"step": "reactivated"}]})
                assert "reactivated" in read()
            with installed_services(root, url, "checklist", management=True, restart=True):
                assert "No active checklist." in read()
            assert all(r["tools"] == requests[0]["tools"] for r in requests)
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("plugin", ["skill", "web_fetch", "lsp", "web_search", "artifact", "bunshin"])
def test_installed_service_reactivation(plugin):
    requests = []
    operations = iter(("disable", None, "enable", None, "reload", None))

    def respond(req):
        requests.append(req)
        n = len(requests)
        op = next(operations)
        if op is None:
            return _text_reply(f"done{n}", "Checked.")
        return _tool_calls_reply(f"reply{n}", [(f"op{n}", "call_tool", {
            "alias": "manage_plugin", "arguments": {"name": plugin, "operation": op},
        })])

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            for turn in range(3):
                with installed_services(root, url, plugin, management=True, restart=turn > 0):
                    n = len(requests) + 1
                    frames = _send_socket_turn(root / "pal.sock", f"Stage {turn}", f"service-{turn}")
                    assert "Checked." in "".join(f.get("text") or "" for f in frames), frames
                    msg = next(m for m in requests[-1]["messages"] if m.get("tool_call_id") == f"op{n}")
                    result = _message_texts({"messages": [msg]})
                    assert '"status":"ok"' in result, result
                    assert ('"attached":true' if turn else '"attached":false') in result, result
            assert all(r["tools"] == requests[0]["tools"] for r in requests)
    finally:
        server.shutdown()
        server.server_close()
