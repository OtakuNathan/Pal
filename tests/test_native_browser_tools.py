"""Exercise the browser via the Portal facet and an isolated installed resident."""
from tests import native_facet_calls as fixture_calls
import base64
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
import re
from pathlib import Path
import shutil
import tempfile
import threading

import pytest

from pal.execution import native_tool_facet as facet
from pal.plugins.settings import PluginSettings
from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import confirmed_socket_reset, installed_services
from tests.test_native_artifact_read_repository import native_module  # noqa: F401


MODULE = "pal.plugins_builtin.web_fetch.native_tools"


def _declare(root):
    (root / "config").mkdir()
    (root / "config/native_tool_providers.json").write_text(json.dumps({"modules": [MODULE]}))
    PluginSettings(root).set("plugin.enabled:web_fetch", True)


@pytest.mark.parametrize("case", ["role", "disabled", "removal"])
def test_browser_refuses_nonresident_root(tmp_path, case):
    _declare(tmp_path)
    if case == "role":
        (tmp_path / "role_pack.json").write_text("{}")
    elif case == "disabled":
        PluginSettings(tmp_path).set("plugin.enabled:web_fetch", False)
    else:
        records = tmp_path / "packages/records"
        records.mkdir(parents=True)
        (records / "plugin-web_fetch.json").write_text('{"status":"uninstalling"}')
    assert facet.open_installed_tool_facet(str(tmp_path), "", (("web_fetch", "0.2.0"),)) == 1
    assert not (tmp_path / "data").exists()


def test_browser_attachment_and_turn_scope(tmp_path, monkeypatch):
    # Collection may precede a plugin reload. Patch the manager the
    # mounted provider uses and raise its matching service exception.
    from pal.plugins_builtin.web_fetch.native_tools import BrowserServiceManager
    from pal.web_fetch import BrowserServiceError

    _declare(tmp_path)
    root = str(tmp_path)
    assert facet.open_tool_facet(root) == 1
    sessions = []

    def execute(self, *, session_key, action, args, **kwargs):
        sessions.append(session_key)
        if action == "click":
            raise BrowserServiceError("uncertain", state_unknown=True, code="transport")
        assert action == "read"
        return {"document": {"text": "preview", "_full_text": "private full text"}}

    monkeypatch.setattr(BrowserServiceManager, "execute", execute)
    assert facet.open_installed_tool_facet(root, "", (("web_fetch", "0.2.0"),)) == 0
    try:
        tools = {t["alias"]: t for t in json.loads(facet.describe_tool_facet(root))["tools"]}
        assert len(tools) == 23
        hints = tools["read_browser_page"]["next_tool_hints"]
        assert [h["name"] for h in hints] == ["capture_browser_snapshot", "find_browser_text"]
        assert all(set(h) == {"name", "use_when"} for h in hints)
        assert not tools["click_browser_target"].get("next_tool_hints")
        assert [k for k, t in tools.items() if t["mode"] == "direct"] == ["read_browser_page"]

        def invoke(turn, alias="read_browser_page", args=None):
            tool = tools[alias]
            return fixture_calls.invoke_tool_facet(root, (
                turn, "call", alias, tool["canonical"], json.dumps(args or {}), tool["mode"], 0, 0, 1,
            ))

        assert invoke("absent")[-1][0] == "rejected"
        assert not sessions
        for turn in ("one", "two"):
            assert facet.lifecycle_tool_facet(root, 1, turn) == 0
            reply = invoke(turn)
            assert reply[:3] == (True, True, "ok"), reply
            assert "private full text" not in reply[3]
            path = Path(json.loads(reply[4])["document"]["text_file"]["file_path"])
            assert path.read_text() == "private full text"
            if turn == "one":
                assert fixture_calls.settle_tool_delivery_facet(root, reply[11], 2) == 0
                assert not path.exists()
            else:
                assert fixture_calls.settle_tool_delivery_facet(root, reply[11], 1) == 0
                assert fixture_calls.settle_tool_delivery_facet(root, reply[11], 3) == 0
                failed = invoke(turn, "click_browser_target", {"target": "e1"})
                assert failed[-1] == ("failed", "unknown", "reconcile_first"), failed
                assert json.loads(failed[4])["error"]["code"] == "transport"
                model_metadata = json.loads(failed[6][0])
                assert model_metadata["code"] == "transport"
                assert "uncertain" in model_metadata["error"]
                assert "before retrying" in model_metadata["recovery"]
            assert facet.lifecycle_tool_facet(root, 4, turn) == 0
            assert invoke(turn)[-1][0] == "rejected"
        assert len(sessions) == 3 and len(set(sessions)) == 1
    finally:
        assert facet.close_tool_facet(root) == 0
    assert path.exists()


@pytest.mark.parametrize("finish", ["screenshot", "compact", "reset", "artifact_reload"])
def test_installed_browser_turns(finish):
    from pal.memory.persistence.journal import open_resident_journal

    assets = os.environ.get("PAL_TEST_BROWSER_ASSETS")
    if not assets or not os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX"):
        pytest.skip("requires a private Playwright CLI and Chromium fixture and installed bundle")

    class Page(BaseHTTPRequestHandler):
        def do_GET(self):
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.end_headers()
            self.wfile.write(b"<title>Fixture</title><p>resident-browser-proof " + b"body " * 350 + b"only-in-file</p>")

    page = ThreadingHTTPServer(("127.0.0.1", 0), Page)
    thread = threading.Thread(target=page.serve_forever, daemon=True)
    thread.start()
    requests = []

    def respond(req):
        requests.append(req)
        n = len(requests)
        if n in (1, 3):
            args = {"max_chars": 1000}
            if n == 1:
                args["url"] = f"http://127.0.0.1:{page.server_port}/"
            return _tool_calls_reply(f"read{n}", [(f"read{n}", "read_browser_page", args)])
        if n == 5 and finish == "compact":
            return _text_reply("summary", json.dumps({
                "schema": "pal.compaction.continuity.v1", "kind": "pal", "summary": {"summary": "Read the page."},
                "continuity": {"constraints": [], "state": [], "decisions": [], "references": []},
                "retained_result_refs": [],
            }))
        if finish == "artifact_reload" and 4 <= n <= 10:
            op = {5: "detach", 7: "attach", 9: "reload"}.get(n)
            action = ({"alias": "manage_plugin", "arguments": {"name": "artifact", "operation": op}}
                      if op else {"alias": "capture_browser_screenshot", "arguments": {}})
            return _tool_calls_reply(f"action{n}", [(f"action{n}", "call_tool", action)])
        if n == 5 and finish == "screenshot":
            source = next(m for m in req["messages"] if m.get("tool_call_id") == "read3")
            rendered = _message_texts({"messages": [source]})
            match = re.search(r"text_file.{0,200}?snapshot_id[^a-f0-9]{1,12}([a-f0-9]{32})", rendered, re.S)
            if match:
                return _tool_calls_reply("full", [("full", "read_result_snapshot", {
                    "snapshot_id": match[1], "offset": 1600, "limit": 1000,
                })])
        if n == 4 and finish == "screenshot":
            return _tool_calls_reply("capture", [("shot", "call_tool", {"alias": "capture_browser_screenshot", "arguments": {}})])
        return _text_reply(f"done{n}", "Browser checked.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            from pal.plugins.layout import roster
            def browser_assets(stores):
                state = stores / "web_fetch"
                state.mkdir(mode=0o700, exist_ok=True)
                for subdir in ("tooling/current", "browsers"):
                    shutil.copytree(Path(assets) / subdir, state / "data/web_fetch" / subdir, symlinks=True)
            plan = roster({"web_fetch": {}, "artifact": {}}, management=finish == "artifact_reload")
            with installed_services(root, url, "web_fetch", "artifact", host_plan=plan, state_fixture=browser_assets):
                for i in (1, 2):
                    frames = _send_socket_turn(root / "pal.sock", f"Inspect page {i}", f"req-{i}")
                    assert "Browser checked." in "".join(f.get("text") or "" for f in frames), frames
                    call_id = "read1" if i == 1 else "read3"
                    tool, = [m for m in requests[1 if i == 1 else 3]["messages"]
                             if m.get("role") == "tool" and m.get("tool_call_id") == call_id]
                    reply = _message_texts({"messages": [tool]})
                    assert "resident-browser-proof" in reply and "only-in-file" not in reply, reply[-2000:]
                    assert "snapshot_id" in reply and "sidecars/web_fetch" not in reply, reply[-1200:]
            if finish == "artifact_reload":
                assert len(requests) == 11
                for n in range(4, 11):
                    tool = next(m for m in requests[n]["messages"] if m.get("tool_call_id") == f"action{n}")
                    reply = _message_texts({"messages": [tool]})
                    if n % 2:
                        assert '"status":"ok"' in reply, reply
                        assert ('"attached":false' if n == 5 else '"attached":true') in reply, reply
                    elif n == 6:
                        assert "artifact owner is unavailable" in reply, reply
                    else:
                        assert "Browser screenshot registered" in reply, reply
            elif finish == "screenshot":
                assert len(requests) == 6, reply[-1200:]
                assert "only-in-file" in _message_texts(requests[5]), _message_texts(requests[5])[-1800:]
                assert "Browser screenshot registered" in _message_texts(requests[4]), _message_texts(requests[4])[-2000:]
            else:
                assert len(requests) == 4
            assert all(r["tools"] == requests[0]["tools"] for r in requests)
            assert not list((root / "sidecars/web_fetch/data/result-snapshots").glob("*.txt"))
            captures = list((root / "data/result-snapshots").glob("*.txt"))
            assert sum("only-in-file" in p.read_text() for p in captures) == 2
            journal = open_resident_journal(root, read_only=True).read()
            inventory = journal["modules"]["execution"]["payload"]["result_snapshots"]["refs"]
            assert len(inventory) == len(captures) == 4
            assert {item["path"] for item in inventory} == {str(p) for p in captures}
            assert {item["origin_call_id"] for item in inventory} == {"read1", "read3"}
            assert "snapshot_refs" not in json.dumps(requests)
            if finish in {"compact", "reset"}:
                unrelated = captures[0].with_name("f" * 32 + ".txt")
                with unrelated.open("x") as stream:
                    stream.write("unowned")
                with installed_services(root, url, "web_fetch", "artifact", restart=True):
                    if finish == "reset":
                        confirmed_socket_reset(root / "pal.sock")
                    else:
                        frames = _send_socket_turn(root / "pal.sock", "/compact UTC", "req-compact")
                        assert frames[-1]["type"] == "done", frames
                assert unrelated.read_text() == "unowned"
                assert len(requests) == (5 if finish == "compact" else 4)
                assert all(not p.exists() for p in captures)
                journal = open_resident_journal(root, read_only=True).read()
                assert journal["modules"]["execution"]["payload"]["result_snapshots"]["refs"] == []
    finally:
        server.shutdown()
        server.server_close()
        page.shutdown()
        page.server_close()
        thread.join()


@pytest.mark.parametrize("order", ["artifact_first", "browser_first", "no_artifact"])
def test_screenshot_uses_only_mounted_owner_and_retires_on_abort(tmp_path, monkeypatch, native_module, order):
    def screenshot(self, *, action, **kwargs):
        assert action == "screenshot"
        png = Path(__file__).resolve().parents[1] / "docs/assets/pal-avatar.png"
        return {"png_base64": base64.b64encode(png.read_bytes()).decode(), "page": {"url": "https://example.com/"}}

    _declare(tmp_path)
    root = str(tmp_path)
    modules = [MODULE]
    if order != "no_artifact":
        modules.insert(int(order == "browser_first"), "pal.plugins_builtin.artifact.native_tools")
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": modules}))
    from pal.plugins_builtin.web_fetch.native_tools import BrowserServiceManager

    monkeypatch.setattr(BrowserServiceManager, "execute", screenshot)
    assert facet.open_installed_tool_facet(root, "", (("web_fetch", "0.2.0"),)) == 0
    try:
        assert facet.lifecycle_tool_facet(root, 1, "turn") == 0
        tools = {t["alias"]: t for t in json.loads(facet.describe_tool_facet(root))["tools"]}

        def invoke(alias, args):
            return fixture_calls.invoke_tool_facet(root, (
                "turn", alias, alias, tools[alias]["canonical"], json.dumps(args), "indirect", 0, 0, 1,
            ))

        shot = invoke("capture_browser_screenshot", {})
        assert shot[:3] == (True, True, "ok"), shot
        saved = json.loads(shot[4])
        if order == "no_artifact":
            assert saved["registration"] == "unavailable" and not shot[11] and not shot[12]
            assert Path(saved["artifact"]["local_cached_path"]).is_file()
            return
        assert saved["registration"] == "registered", saved.get("registration_error")
        assert shot[12][0][3] == (saved["artifact_id"],)
        assert fixture_calls.settle_tool_delivery_facet(root, shot[11], 2) == 0
        gone = invoke("inspect_artifact_info", {"artifact_id": saved["artifact_id"]})
        assert not gone[1] and json.loads(gone[4])["reason"] == "artifact_handler_retired"
    finally:
        assert facet.close_tool_facet(root) == 0


def test_staging_artifact_withdrawal_does_not_rebind_old_browser_calls(tmp_path, monkeypatch, native_module):
    def screenshot(self, *, action, **kwargs):
        assert action == "screenshot"
        png = Path(__file__).resolve().parents[1] / "docs/assets/pal-avatar.png"
        return {"png_base64": base64.b64encode(png.read_bytes()).decode(), "page": {"url": "https://example.com/"}}

    _declare(tmp_path)
    root = str(tmp_path)
    artifact = "pal.plugins_builtin.artifact.native_tools"
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": [MODULE, artifact]}))
    from pal.plugins_builtin.web_fetch.native_tools import BrowserServiceManager

    monkeypatch.setattr(BrowserServiceManager, "execute", screenshot)
    assert facet.open_installed_tool_facet(root, "", (("web_fetch", "0.2.0"), ("artifact", "1.0.0"))) == 0
    try:
        assert facet.lifecycle_tool_facet(root, 1, "turn") == 0
        tools = {t["alias"]: t for t in json.loads(facet.describe_tool_facet(root))["tools"]}

        def shot(generation, call):
            alias = "capture_browser_screenshot"
            result = fixture_calls.invoke_tool_generation(root, generation, (
                "turn", call, alias, tools[alias]["canonical"], "{}", "indirect", 0, 0, 1,
            ))
            assert result[:3] == (True, True, "ok"), result
            return json.loads(result[4])["registration"], result[11]

        assert json.loads(fixture_calls.stage_tool_generation(root, 1, 2, artifact, False))["ok"]
        assert shot(2, "candidate") == ("unavailable", None)
        status, delivery = shot(1, "published")
        assert status == "registered" and delivery
        assert fixture_calls.release_tool_generation(root, 2) == 0
        assert fixture_calls.settle_tool_delivery_facet(root, delivery, 2) == 0
        status, delivery = shot(1, "after-rollback")
        assert status == "registered" and delivery
        assert json.loads(fixture_calls.stage_tool_generation(root, 1, 3, artifact, False))["ok"]
        assert shot(3, "withdrawn") == ("unavailable", None)
        assert not json.loads(fixture_calls.stage_tool_generation(root, 3, 4, artifact, True))["ok"]
        assert fixture_calls.settle_tool_delivery_facet(root, delivery, 2) == 0
        assert fixture_calls.release_tool_generation(root, 1) == 0
        assert shot(3, "drained") == ("unavailable", None)
    finally:
        assert facet.close_tool_facet(root) == 0
