"""Plugin management through the installed resident and an offline model."""
import json
import os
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


def test_installed_search_examples_stay_fixed_while_domains_change():
    requests = []
    steps = [
        ("search_tools", {}),
        ("search_tools", {"domain": "checklist"}),
        ("call_tool", {"name": "manage_plugin", "args": {"name": "checklist", "operation": "detach"}}),
        ("search_tools", {}),
        ("search_tools", {"domain": "checklist"}),
        ("search_tools", {"query": "list plugins"}),
    ]

    def respond(req):
        index = len(requests)
        requests.append(req)
        if index == len(steps):
            return _text_reply("finish", "Checked.")
        name, args = steps[index]
        return _tool_calls_reply(f"search{index}", [(f"step{index}", name, args)])

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, "checklist", management=True):
                frames = _send_socket_turn(root / "pal.sock", "Check discovery.", "search")
                assert "Checked." in str(frames), frames
    finally:
        server.shutdown()
        server.server_close()

    assert len(requests) == len(steps) + 1
    tools = requests[0]["tools"]
    assert all(request["tools"] == tools for request in requests)
    search, = [t["function"] for t in tools if t["function"]["name"] == "search_tools"]
    description = search["description"]
    for domain in ("artifact", "browser", "checklist", "execution", "plugin", "skill",
                   "proactive", "web", "bunshin", "lsp", "mcp", "channel", "core", "emotion",
                   "failure", "file", "llm", "memory", "shell"):
        assert description.count(f"- {domain}:") == 1
    assert "search_tools()" in description and "search_tools(domain=...)" in description
    assert "Omit the domain" in description
    assert "Common first-party domains" not in _message_texts(requests[0])

    def result(index):
        message, = [m for m in requests[index + 1]["messages"] if m.get("tool_call_id") == f"step{index}"]
        return _message_texts({"messages": [message]})

    assert '"available_domains"' in result(0) and '"checklist"' in result(0)
    assert '"directory"' in result(1) and "read_checklist" in result(1)
    assert '"attached":false' in result(2)
    assert '"available_domains"' in result(3) and '"checklist"' not in result(3)
    assert '"available_domains"' in result(4) and '"plugin"' in result(4)
    assert "read_checklist" not in result(4)
    assert "list_plugins" in result(5)
    for index in (0, 1, 3):
        assert "No tools matched" not in result(index)
        assert "Stop repeating discovery" not in result(index)
    assert "Unknown or unavailable domain" in result(4)


def test_installed_domain_alias_follows_the_provider_generation():
    requests = []
    search = ("search_tools", {"domain": "avatar"})
    steps = [search, ("call_tool", {"alias": "manage_plugin", "arguments": {"name": "emotion", "operation": "detach"}}),
             search, ("call_tool", {"alias": "manage_plugin", "arguments": {"name": "emotion", "operation": "attach"}}), search]

    def respond(req):
        index = len(requests)
        requests.append(req)
        if index < len(steps):
            name, args = steps[index]
            return _tool_calls_reply(f"domain{index}", [(f"item{index}", name, args)])
        return _text_reply("finish", "Checked.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, "emotion", management=True):
                frames = _send_socket_turn(root / "pal.sock", "Check provider discovery.", "domains")
                assert "Checked." in str(frames), frames
        assert len(requests) == len(steps) + 1
        assert all(req["tools"] == requests[0]["tools"] for req in requests)
        results = [_message_texts({"messages": [next(m for m in req["messages"] if m.get("tool_call_id") == f"item{i}")]})
                   for i, req in enumerate(requests[1:])]
        assert "show_emotion" in results[0] and "show_emotion" in results[4], results
        assert '"attached":false' in results[1] and '"attached":true' in results[3], results
        assert "show_emotion" not in results[2] and "avatar" in results[2], results
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("batched", [False, True], ids=["scalar", "one-model-batch"])
def test_installed_management_preserves_or_replaces_the_live_instance(batched):
    requests = []

    def manage(operation, name="checklist"):
        return "call_tool", {"alias": "manage_plugin", "arguments": {"name": name, "operation": operation}}

    read = "call_tool", {"name": "read_checklist", "args": {}}
    steps = [
        ("upsert_checklist", {"plan": [{"step": "keep this item"}]}),
        manage("attach"), read, manage("reload"), read, manage("detach"), read,
        manage("attach"), read, manage("detach", "memory"), read,
    ]

    calls = [(f"call{i}", name, args) for i, (name, args) in enumerate(steps)]
    batches = [calls] if batched else [[call] for call in calls]

    def respond(req):
        n = len(requests)
        requests.append(req)
        if n < len(batches):
            return _tool_calls_reply(f"step{n}", batches[n])
        return _text_reply(f"done{n}", "Checked.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, "checklist", management=True):
                for turn in range(4):
                    frames = _send_socket_turn(root / "pal.sock", "Check tools.", f"check-{turn}")
                    if len(requests) > len(batches):
                        break
                assert "Checked." in "".join(f.get("text") or "" for f in frames), frames
        assert len(requests) == len(batches) + 1
        assert all(req["tools"] == requests[0]["tools"] for req in requests)
        assert "manage_plugin" not in {t["function"]["name"] for t in requests[0]["tools"]}
        if batched:
            ids = [m["tool_call_id"] for m in requests[1]["messages"] if m["role"] == "tool"]
            assert ids == [call[0] for call in calls]
        results = [_message_texts({"messages": [next(m for m in req["messages"] if m.get("tool_call_id") == call_id)]})
                   for req, batch in zip(requests[1:], batches, strict=True) for call_id, _, _ in batch]
        assert '"generation":1' in results[1] and "keep this item" in results[2], results
        assert '"generation":3' in results[3] and "No active checklist." in results[4], results
        assert '"attached":false' in results[5] and "No active checklist." not in results[6], results
        assert '"generation":5' in results[7] and "No active checklist." in results[8], results
        assert "No independently manageable" in results[9] and "No active checklist." in results[10], results
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("name,version", [
    ("emotion", "0.1.0"),
    ("bunshin", "0.1.0"), ("artifact", "1.0.0"), ("checklist", "1.0.0"), ("skill", "1.0.0"), ("web_search", "0.1.0"),
    ("web_fetch", "0.2.0"), ("lsp", "0.1.0"), ("proactive", "1.0.0"),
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
        candidate = (name, version, False, (), True) if name in {"skill","proactive"} else (name, version, False)
        assert facet.open_installed_tool_facet(root, module if name == "bunshin" else "", (candidate,)) == 0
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
                    assert "Logical unload already committed" in response and "Do not repeat the unload" in response
                    assert "took effect" in response and "Do not repeat applied steps" in response, response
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


@pytest.mark.parametrize("plugin", ["skill", "web_fetch", "lsp", "web_search", "artifact", "bunshin", "proactive"])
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
            if plugin == "proactive":
                from tests.test_native_proactive_tools import ORACLE
                from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
                _legacy(root, ORACLE, "preserved")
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


def _install_dependency_fixture(builtin, declarations):
    # Only the copied package and the synthetic runtime know this chain.
    for name, required in declarations:
        folder = builtin / name
        folder.mkdir()
        (folder / "__init__.py").touch()
        (folder / "native_direct.json").write_text("[]")
        (folder / "plugin.toml").write_text(f'''plugin_id = "{name}"
entrypoint = "pal.plugins_builtin.{name}.native_tools"
version = "1.0.0"
enabled_by_default = true
lifecycle_protocol = "raii.v1"
module_id = "{name}"
requires_plugins = {json.dumps(required)}
requires_ports = []
''')
        (folder / "native_tools.py").write_text('''from pal.execution.native_tool_facet import FacetToolDescriptor, FacetToolSession, FacetToolOutcome

PAL_TOOL_FACET_API = 3

def register_native_tools(add, root, policy):
    import sys
    from pathlib import Path
    if "--describe" not in sys.argv:
        root = Path(__file__).resolve().parents[4]
    name = __name__.split(".")[-2]
    def record(action):
        with (root / "order.txt").open("a") as f:
            print(action + name, file=f)
    if (root / ("reject-" + name)).exists():
        raise ValueError("fixture registration rejected")
    record("+")
    add(FacetToolDescriptor("read_" + name, "op_read_" + name, "Read " + name, {"type":"object"},
                            is_parallel_safe=False, mode="indirect", domain="system", module_id=name, namespace="operation", family=name), lambda *_: (True, name) if (root / "invalid-outcome").exists() else FacetToolOutcome(True, name))
    def close():
        record("-")
        if (root / ("fail-close-" + name)).exists():
            raise RuntimeError("cleanup refused")
    return FacetToolSession(close=close, search_records={"read_" + name: {
        "domain":"system", "purpose":"Read " + name, "use_when":"Inspect the installed service.",
        "do_not_use_when":"Changing a service.", "input_contract":{"type":"object"}, "tags": [],
        "execution":{"effect_kind":"local_read", "retry_policy":"automatic"}}})
''')


@pytest.mark.parametrize("scenario", ["chain", "two_parents", "cleanup"])
def test_installed_dependency_order_and_restore(scenario):
    declarations = (("base", []), ("middle", ["base"]), ("leaf", ["middle"]))
    if scenario == "two_parents":
        declarations = (("alpha", []), ("beta", []), ("leaf", ["alpha", "beta"]))
    requests = []
    pending = []

    def respond(req):
        n = len(requests)
        requests.append(req)
        if pending:
            return _tool_calls_reply(f"op{n}", [(f"call{n}", "call_tool", {
                "alias": "manage_plugin", "arguments": pending.pop(),
            })])
        return _text_reply(f"done{n}", "Checked.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            order = root / "order.txt"

            def service(restart=False):
                return installed_services(
                    root, url, *(name for name, _ in reversed(declarations)), management=True,
                    restart=restart, package_fixture=lambda folder: _install_dependency_fixture(folder, declarations),
                )

            def manage(name, operation, *, ok=True):
                n = len(requests)
                pending.append(dict(name=name, operation=operation))
                frames = _send_socket_turn(root / "pal.sock", f"Stage {n}", f"stage-{n}")
                assert "Checked." in "".join(f.get("text") or "" for f in frames), frames
                msg = next(m for m in requests[-1]["messages"] if m.get("tool_call_id") == f"call{n}")
                result = _message_texts({"messages": [msg]})
                assert ('"status":"ok"' if ok else '"status":"error"') in result, result
                return result

            def expect(*rows):
                assert order.read_text().splitlines() == list(rows)
                order.write_text("")

            if scenario == "two_parents":
                with service():
                    expect("+alpha", "+beta", "+leaf")
                    manage("alpha", "disable")
                    manage("beta", "disable")
                    expect("-leaf", "-alpha", "-beta")
                    manage("alpha", "enable")
                    expect("+alpha")
                    manage("beta", "enable")
                    expect("+beta", "+leaf")
                    manage("alpha", "disable")
                    manage("beta", "disable")
                    expect("-leaf", "-alpha", "-beta")
                with service(restart=True):
                    expect()
                    manage("beta", "enable")
                    expect("+beta")
                    manage("alpha", "enable")
                    expect("+alpha", "+leaf")
                expect("-leaf", "-alpha", "-beta")
                assert all(req["tools"] == requests[0]["tools"] for req in requests)
                return
            if scenario == "cleanup":
                with service():
                    expect("+base", "+middle", "+leaf")
                    flag = root / "fail-close-middle"
                    flag.touch()
                    receipt = manage("base", "detach", ok=False)
                    assert "Blocked by middle" in receipt and '"attached":true' in receipt, receipt
                    assert '"logical_unload_committed":false' in receipt, receipt
                    expect("-leaf", "-middle")
                    assert "Blocked by middle" in manage("base", "detach", ok=False)
                    expect()
                    flag.unlink()
                return
            with service():
                expect("+base", "+middle", "+leaf")
                manage("base", "reload")
                expect("-leaf", "-middle", "-base", "+base", "+middle", "+leaf")
                manage("base", "detach")
                expect("-leaf", "-middle", "-base")
                manage("leaf", "attach")
                expect("+base", "+middle", "+leaf")
                manage("leaf", "disable")
                manage("base", "reload")
                expect("-leaf", "-middle", "-base", "+base", "+middle")
                manage("leaf", "enable")
                manage("base", "disable")
                expect("+leaf", "-leaf", "-middle", "-base")
                assert "dependency disabled" in manage("middle", "attach", ok=False)
                expect()
            with service(restart=True):
                expect()
                manage("base", "enable")
                expect("+base", "+middle", "+leaf")
                (root / "reject-leaf").touch()
                receipt = manage("base", "reload", ok=False)
                assert "Dependent restoration failed" in receipt and '"attached":true' in receipt, receipt
                expect("-leaf", "-middle", "-base", "+base", "+middle")
                (root / "reject-leaf").unlink()
                manage("leaf", "attach")
                expect("+leaf")
            expect("-leaf", "-middle", "-base")
            assert all(req["tools"] == requests[0]["tools"] for req in requests)
    finally:
        server.shutdown()
        server.server_close()


def _check_installed_images(proc):
    process = Path(f"/proc/{proc.pid}")
    if not (process / "maps").is_file():
        return
    prefix = Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"]).resolve()
    assert (process / "exe").samefile(prefix / "bin/pal-native")
    loaded = (process / "maps").read_text()
    images = prefix / "lib/pal-native"
    for image in ("libpal_native_model_host.so", "pal_model_openai_completion.so", "libpal_native_ir.so"):
        assert str(images / image) in loaded
    assert "libpython" not in loaded
    assert "libpal_native_python_channel_image.so" not in loaded
    assert "_pal_native_resident" not in loaded


def test_installed_composition_without_plugins_restores_native_history():
    requests = []

    def respond(req):
        requests.append(req)
        return _text_reply(f"reply{len(requests)}", f"Receipt {len(requests)}.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            for index in (1, 2):
                with installed_services(root, url, public_cli=True, restart=index == 2) as proc:
                    frames = _send_socket_turn(root / "pal.sock", f"Check {index}.", f"turn-{index}")
                    assert f"Receipt {index}." in str(frames), frames
                    _check_installed_images(proc)
        assert len(requests) == 2
        assert "Receipt 1." in _message_texts(requests[1])
    finally:
        server.shutdown()
        server.server_close()


def test_installed_composition_preserves_memory_and_tool_surface_across_reload_and_restart():
    from tests.isolated_demo.developer.test_native_memory_index_refresh import _index_rows
    from tests.test_native_mcp_tools import _server

    from pal.foundation import PalV2Database
    from pal.proactive import ProactiveRepository
    from tests.test_native_proactive_tools import _role_schema

    plugins = ("artifact", "bunshin", "checklist", "dreaming", "emotion", "lsp", "mcp", "proactive", "skill", "web_fetch", "web_search")
    requests = []
    actions = []
    expected = {}
    pending_reload = None
    busy_retries = 0

    def schedule(alias, args, marker):
        call_id = f"call{len(expected)}"
        expected[call_id] = marker
        if alias in {"recall_memory", "list_proactive_tasks", "show_emotion"}:
            actions.append((call_id, alias, args))
        else:
            actions.append((call_id, "call_tool", {"alias": alias, "arguments": args}))

    def respond(req):
        nonlocal pending_reload, busy_retries
        requests.append(req)
        index = len(requests)
        # A scheduler tick can hold the proactive provider during reload.
        # Only repeat a confirmed idle refusal, never an ambiguous mutation.
        if pending_reload is not None:
            call_id, name, args = pending_reload
            pending_reload = None
            reply = next(m for m in req["messages"] if m.get("tool_call_id") == call_id)
            text = _message_texts({"messages": [reply]})
            if busy_retries < 2 and text.startswith("{"):
                receipt, _ = json.JSONDecoder().raw_decode(text)
                if (receipt.get("plugin_id") == "proactive" and receipt.get("operation") == "reload"
                        and receipt.get("status") == "error" and receipt.get("attached") is True
                        and receipt.get("logical_unload_committed") is False
                        and receipt.get("preference_unknown") is False
                        and receipt.get("reason", "").startswith("Plugin busy.")):
                    busy_retries += 1
                    retry_id = f"reload_retry{busy_retries}"
                    expected[retry_id] = expected[call_id]
                    expected[call_id] = "Plugin busy."
                    actions.insert(0, (retry_id, name, args))
        if not actions:
            return _text_reply(f"done{index}", "Checked composition.")
        action = actions.pop(0)
        if action[2].get("arguments") == {"name": "proactive", "operation": "reload"}:
            pending_reload = action
        return _tool_calls_reply(f"op{index}", [action])

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            _server(root)
            owner = PalV2Database(root / "pal.sqlite3")
            try:
                repo = ProactiveRepository(owner=owner)
                owner.peewee_db.create_tables([repo.definitions, repo.runs])
            finally:
                owner.close()
            for restart in (False, True):
                with installed_services(root, url, *plugins, management=True, memory=True,
                                        restart=restart, public_cli=True, channel_fixture=_role_schema, role_models=True,
                                        passive_plugins=("null_channel", "cache_reminder")) as proc:
                    if not restart:
                        before = _index_rows(root)
                        ref = before[0][0]
                        for name in ("skill", "dreaming", "proactive", "emotion"):
                            schedule("manage_plugin", {"name": name, "operation": "reload"},
                                     '"logical_unload_committed":true')
                    schedule("show_emotion", {"emotion": "happy"}, "unavailable")
                    schedule("list_proactive_tasks", {}, '"items":[]')
                    schedule("inspect_lsp_status", {}, "LSP host status:")
                    schedule("inspect_artifact_state", {}, "record_count")
                    schedule("read_skill", {"name": "mcp_demo_prompt_brief"}, "MCP prompt: brief")
                    schedule("recall_memory", {"mem_ref": ref}, "lookup_status: found")
                    schedule("inspect_memory_state", {}, '"fact_count":2')
                    schedule("read_memory_history", {"mem_ref": ref}, '"historical":true')
                    frames = _send_socket_turn(root / "pal.sock", "Check services.", f"check-{restart}")
                    assert "Checked composition." in str(frames), frames
                    assert not actions
                    status = _send_socket_turn(root / "pal.sock", "/dreaming status", f"status-{restart}")
                    assert "idle" in str(status), status
                    _check_installed_images(proc)
                    assert _index_rows(root) == before
        assert len(requests) == len(expected) + 2
        assert all(req["tools"] == requests[0]["tools"] for req in requests)
        names = {t["function"]["name"] for t in requests[0]["tools"]}
        assert {"recall_memory", "start_bunshin_workflow", "read_browser_page", "search_web", "upsert_checklist"} <= names
        assert not names.intersection({"manage_plugin", "read_skill", "inspect_memory_state", "read_memory_history"})
        results = {}
        for req in requests:
            for message in req["messages"]:
                if message.get("role") == "tool":
                    results.setdefault(message["tool_call_id"], _message_texts({"messages": [message]}))
        for call_id, marker in expected.items():
            assert marker in results[call_id], results[call_id]
            if marker == "lookup_status: found":
                assert ref in results[call_id]
    finally:
        server.shutdown()
        server.server_close()


def test_installed_composition_from_fresh_wizard():
    import asyncio
    import subprocess
    from tests.isolated_demo.developer.test_native_independent_legacy_resident import run_matrix_session
    from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION

    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("requires an isolated installation")
    requests = []

    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            return _tool_calls_reply("first", [("inventory", "list_proactive_tasks", {})])
        if "The final visible JSON checkpoint" in _message_texts(req) or "<compact_source" in _message_texts(req):
            from pal.llm.continuity_compaction import CONTINUITY_FIELDS
            return _text_reply("summary", json.dumps({
                "schema": "pal.compaction.continuity.v1", "kind": "pal",
                "summary": {"summary": "Checklist detached."},
                "continuity": {field: [] for field in CONTINUITY_FIELDS}, "memory_candidates": [],
            }))
        if len(requests) == 3:
            return _tool_calls_reply("remove", [("detach", "call_tool", {
                "alias": "manage_plugin", "arguments": {"name": "checklist", "operation": "detach"},
            })])
        return _text_reply("done", "Ready.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            subprocess.run([Path(prefix).absolute() / "bin/python", "-I", "-c", """
from pathlib import Path
import json, sys
from unittest.mock import patch
from pal.wizard import cli
from pal.wizard.prompts import WizardChannel, WizardCollectedData, WizardIdentity, WizardLLMEndpoint

root = Path(sys.argv[1])
endpoint = WizardLLMEndpoint(
    endpoint_id="fixture-offline", model_id="offline", wire_shape="openai_completion",
    base_url=sys.argv[2], api_key=None, context_window=65536, max_output_tokens=256,
    thinking_levels=["off"], default_thinking_level="off", supports_tools=True,
    supports_streaming=False, supports_vision=False, priority=0, provider="fixture",
    credential_ref="PAL_SYNTHETIC_HOST_KEY", capabilities_blob=json.load(sys.stdin),
)
data = WizardCollectedData(
    WizardIdentity("Fixture", "en", None, None, [], "UTC"), [endpoint],
    WizardChannel("socket_default", "socket", str(root / "pal.sock")), endpoint.endpoint_id,
)
with patch.object(cli, "run_interactive_wizard", return_value=(root, data)), patch.object(cli, "_prompt_service_setup", return_value=None):
    sys.exit(cli.run_setup_wizard(runtime_root=root))
""", root, url], cwd=root, check=True, text=True, input=json.dumps(DECLARATION))
            with installed_services(root, url, restart=True, public_cli=True):
                assert (root / "data/conversation-history").is_dir()
                assert json.loads((root / "data/core/history-layout.json").read_text()) == {
                    "schema_version": 1, "phase": "done",
                }
                frames = _send_socket_turn(root / "pal.sock", "Check fresh setup.", "first")
                assert "Ready." in str(frames), frames
                assert len(requests) == 2
                assert '"items":[]' in _message_texts(requests[1])
                names = {tool["function"]["name"] for tool in requests[0].get("tools", [])}
                assert {"recall_memory", "list_proactive_tasks", "upsert_checklist", "show_emotion"} <= names
                optional = {"read_file", "write_file", "edit_file", "run_shell",
                            "remember_memory", "update_memory", "forget_memory"}
                assert optional <= names
                assert requests[0]["tools"] == requests[1]["tools"]
                replies = asyncio.run(run_matrix_session(
                    root, ["Detach checklist.", "Check again.", "/compact", "Continue."],
                    native=True, installed=True, expected_usage=(24, 10),
                ))
                assert "Ready." in replies[-1], replies
                assert '"attached":false' in _message_texts(requests[3])
                for request in requests[:5]:
                    assert _message_texts(request).count("Use a checklist when multiple delivery phases") == 1
                    assert "<task_flow>" not in _message_texts(request)
                    assert request["tools"] == requests[0]["tools"]
                successor = _message_texts(requests[-1])
                assert "Continue." in successor and "Use a checklist when multiple delivery phases" not in successor
                assert successor.count("<skill_guide>") == 1
                assert successor.count("<memory_guide>") == 1
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("shutdown", [False, True], ids=["interrupt", "sigterm"])
def test_installed_composition_interrupt_discards_unaccepted_reply_across_restart(shutdown):
    from concurrent.futures import ThreadPoolExecutor
    import threading
    import signal
    import subprocess

    entered = threading.Event()
    release = threading.Event()
    requests = []

    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            entered.set()
            assert release.wait(15)
            return _text_reply("interrupted", "Discard this unaccepted answer.")
        return _text_reply("recovered", "Resumed safely.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            sock = root / "pal.sock"
            closed = {}
            with installed_services(root, url, "checklist", management=True, public_cli=True,
                                    closed_event=closed) as proc:
                with ThreadPoolExecutor(max_workers=1) as pool:
                    active = pool.submit(_send_socket_turn, sock, "Hold this request.", "active")
                    try:
                        assert entered.wait(10)
                        if shutdown:
                            proc.send_signal(signal.SIGTERM)
                            with pytest.raises(subprocess.TimeoutExpired):
                                proc.wait(timeout=0.15)
                        else:
                            ack = _send_socket_turn(sock, "/interrupt", "stop")
                            assert "Interrupt requested" in str(ack), ack
                        assert not active.done()
                    finally:
                        release.set()
                    frames = active.result(timeout=20)
                    assert frames[-1]["finish_reason"] == "interrupted", frames
                    assert "Discard this" not in str(frames)
                    if shutdown:
                        assert proc.wait(timeout=15) == 0
            assert closed["common_resident"] and closed["configuration_closed"], closed
            assert closed["delivery_failed"] == closed["route_write_failed"] == 0, closed
            assert closed["outbox_accepted"] == closed["delivered"] == (1 if shutdown else 2), closed
            # /interrupt returns its own ACK but never becomes the ordinary reply route.
            assert closed["route_writes"] == closed["route_committed"] == 1, closed
            with installed_services(root, url, restart=True, public_cli=True):
                frames = _send_socket_turn(sock, "Next question.", "next")
                assert "Resumed safely." in str(frames), frames
            assert len(requests) == 2
            assert "Discard this" not in _message_texts(requests[-1])
            assert requests[0]["tools"] == requests[1]["tools"]
    finally:
        release.set()
        server.shutdown()
        server.server_close()


def test_default_native_provider_imports_do_not_load_python_model_or_workflow_owners():
    import subprocess
    import sys
    # Host-side planning reads static grants without importing the plugin implementations.
    # Third-party code and the individual managers run in their own interpreters.
    subprocess.run([sys.executable, "-c", """
import importlib
import sys
for provider in sys.argv[1:]:
    importlib.import_module(provider)
    loaded = sorted(name for name in sys.modules
                    if name == "pal.llm" or name.startswith("pal.llm.")
                    or name in {"pal.bunshin.service", "pal.bunshin.workflow_catalog",
                                "pal.memory.history_contracts", "pal.packages.notifications",
                                "pal.bunshin.source", "pal.core.runtime_state",
                                "pal.lsp.manager", "pal.lsp.connector", "pal.mcp.connector",
                                "pal.core.native_resident_manifest", "pal.memory.persistence.checkpoint",
                                "pal.memory.persistence.journal_fence", "pal.memory.persistence.journal_wire"})
    assert not loaded, (provider, loaded)
""", "pal.plugins.layout", "pal.shared.tool_protocol"], cwd=Path(__file__).resolve().parents[1] / "python",
                   check=True, timeout=30)


def test_sidecar_package_exports_keep_the_manager_and_connector_types():
    from pal.lsp import AsyncLspConnector, LspManager, LspProtocolError
    from pal.lsp import connector as lsp_connector
    from pal.lsp import manager
    from pal.mcp import AsyncStdioMcpConnector, McpConnector
    from pal.mcp import connector as mcp_connector

    assert LspManager is manager.LspManager
    assert AsyncLspConnector is lsp_connector.AsyncLspConnector
    assert LspProtocolError is lsp_connector.LspProtocolError
    assert AsyncStdioMcpConnector is mcp_connector.AsyncStdioMcpConnector
    assert McpConnector is mcp_connector.McpConnector


def test_installed_emotion_uses_only_current_renderers():
    def package(builtin):
        _install_dependency_fixture(builtin, (("panel", ["emotion"]),))
        with (builtin / "panel/plugin.toml").open("a") as stream:
            stream.write('\n[native_tools]\nregistration = "service.v1"\n')
        (builtin / "panel/native_tools.py").write_text('''from pal.emotion import EmotionReceiver
from pal.execution.native_tool_facet import FacetToolSession
from pal.plugins_builtin.emotion_contract import publish_renderer

PAL_TOOL_FACET_API = 3

def register_service_native_tools(add, root, policy, *, enabling=False):
    log = root / "display.txt"
    def record(value):
        with log.open("a") as stream:
            print(value, file=stream)
    record("open")
    def broken(value):
        raise RuntimeError("display offline")
    def receivers():
        return [
            EmotionReceiver("failed", frozenset({"happy"}), broken),
            EmotionReceiver("panel", frozenset({"happy"}), record),
        ]
    return FacetToolSession(close=lambda: record("close"), publication=publish_renderer(receivers))
''')

    def manage(operation):
        return "call_tool", {"alias": "manage_plugin", "arguments": {"name": "panel", "operation": operation}}

    show = ("show_emotion", {"emotion": "happy"})
    steps = [show, ("show_emotion", {"emotion": "wink"}), manage("reload"), show,
             manage("detach"), show, manage("attach"), show]
    requests = []

    def respond(req):
        n = len(requests)
        requests.append(req)
        if n == len(steps):
            return _text_reply("done", "Checked.")
        alias, args = steps[n]
        return _tool_calls_reply(f"op{n}", [(f"call{n}", alias, args)])

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, "panel", "emotion", management=True, package_fixture=package):
                frames = _send_socket_turn(root / "pal.sock", "Check expressions.", "check-face")
                assert "Checked." in str(frames), frames
            assert (root / "sidecars/panel/display.txt").read_text().splitlines() == [
                "open", "happy", "close", "open", "happy", "close", "open", "happy", "close",
            ]
        assert len(requests) == len(steps) + 1
        assert all(req["tools"] == requests[0]["tools"] for req in requests)
        for i, marker in enumerate(("partial", "unsupported", "logical_unload_committed", "partial",
                                    "logical_unload_committed", "unavailable", "attached", "partial")):
            msg = next(m for m in requests[i + 1]["messages"] if m.get("tool_call_id") == f"call{i}")
            assert marker in _message_texts({"messages": [msg]}), msg
    finally:
        server.shutdown()
        server.server_close()


def test_installed_man_tool_projects_only_requested_contracts(tmp_path):
    requests = []

    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            return _tool_calls_reply("manuals", [
                ("default", "man_tool", {"alias": "read_checklist"}),
                ("output", "man_tool", {"name": "read_checklist", "view": "output"}),
                ("full", "man_tool", {"alias": "read_checklist", "view": "full"}),
                ("missing", "man_tool", {"alias": "search_tools", "view": "output"}),
                ("invalid", "man_tool", {"alias": "read_checklist", "view": False}),
            ])
        return _text_reply("done", "Reviewed.")

    server, url = _start_model_server(respond)
    try:
        root = tmp_path / "runtime"
        with installed_services(root, url, "checklist", management=True):
            frames = _send_socket_turn(root / "pal.sock", "Inspect the tool contracts.")
            assert "Reviewed." in str(frames), frames
        assert len(requests) == 2
        assert requests[0]["tools"] == requests[1]["tools"]
        results = {msg["tool_call_id"]: _message_texts({"messages": [msg]})
                   for msg in requests[1]["messages"] if msg["role"] == "tool"}
        assert '"input_schema"' in results["default"] and '"output_schema"' not in results["default"]
        assert '"input_schema"' not in results["output"] and '"output_schema"' in results["output"]
        assert '"input_schema"' in results["full"] and '"output_schema"' in results["full"]
        assert "No output schema" in results["missing"]
        assert "invalid_arguments" in results["invalid"]
    finally:
        server.shutdown()
        server.server_close()


def test_installed_search_keeps_domain_browsing_separate_from_hits(tmp_path):
    requests = []

    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            return _tool_calls_reply("queries", [
                ("browse", "search_tools", {"domain": " Checklist ", "namespace": "action"}),
                ("filtered", "search_tools", {"domain": "checklist", "namespace": "inspect"}),
                ("exact", "search_tools", {"domain": "checklist", "query": "read_checklist", "facets": True}),
                ("excluded", "search_tools", {"domain": "checklist", "query": "manage_plugin"}),
                ("unknown", "search_tools", {"domain": "absent", "query": "read_checklist"}),
            ])
        return _text_reply("done", "Searched.")

    server, url = _start_model_server(respond)
    try:
        root = tmp_path / "runtime"
        with installed_services(root, url, "checklist", management=True):
            frames = _send_socket_turn(root / "pal.sock", "Browse checklist capabilities.")
            assert "Searched." in str(frames), frames
        results = {msg["tool_call_id"]: _message_texts({"messages": [msg]})
                   for msg in requests[1]["messages"] if msg["role"] == "tool"}
        payload = {name: json.loads(text) for name, text in results.items()}
        assert payload["browse"]["hits"] == []
        directory = {item["alias"] for item in payload["browse"]["directory"]["tools"]}
        assert {"read_checklist", "close_checklist"} <= directory
        assert payload["filtered"]["hits"] == [] and "directory" not in payload["filtered"]
        assert [item["alias"] for item in payload["exact"]["hits"]] == ["read_checklist"]
        assert payload["exact"]["facets"]["modules"] == [{"module_id": "checklist", "count": 1}]
        assert payload["excluded"]["hits"] == [] and '"alias":"manage_plugin"' not in results["excluded"]
        assert payload["unknown"]["hits"] == [] and "directory" not in payload["unknown"]
        assert "checklist" in payload["unknown"]["available_domains"]
    finally:
        server.shutdown()
        server.server_close()


def test_installed_observe_core_reads_live_workload_and_plugin_roster(tmp_path):
    requests = []
    steps = [
        ("search_tools", {"domain": "core", "query": "runtime status"}),
        ("call_tool", {"name": "observe_core", "args": {"mode": "maintenance"}}),
        ("call_tool", {"name": "observe_core"}),
        ("call_tool", {"name": "manage_plugin", "args": {"name": "checklist", "operation": "detach"}}),
        ("call_tool", {"name": "observe_core"}),
        ("call_tool", {"name": "manage_plugin", "args": {"name": "checklist", "operation": "attach"}}),
        ("call_tool", {"name": "observe_core"}),
    ]

    def respond(req):
        index = len(requests)
        requests.append(req)
        if index < len(steps):
            return _tool_calls_reply(f"observe-{index}", [(f"check-{index}", *steps[index])])
        return _text_reply("end", "Observed.")

    server, url = _start_model_server(respond)
    try:
        root = tmp_path / "runtime"
        with installed_services(root, url, "checklist", management=True):
            frames = _send_socket_turn(root / "pal.sock", "Observe core state during changes.")
            assert "Observed." in str(frames), frames
        assert len(requests) == len(steps) + 1
        assert all(req["tools"] == requests[0]["tools"] for req in requests)
        assert "observe_core" not in {tool["function"]["name"] for tool in requests[0]["tools"]}
        results = {msg["tool_call_id"]: _message_texts({"messages": [msg]})
                   for msg in requests[-1]["messages"] if msg["role"] == "tool"}
        assert json.loads(results["check-0"])["hits"][0]["alias"] == "observe_core"
        assert "invalid_arguments" in results["check-1"]
        assert '"attached":false' in results["check-3"] and '"attached":true' in results["check-5"]
        snapshots = [json.loads(results[f"check-{i}"]) for i in (2, 4, 6)]
        assert ["checklist" in snap["detached_modules"] for snap in snapshots] == [False, True, False]
        for snap in snapshots:
            assert snap["active_turns"] == 1 and snap["queued_events"] == 0
            assert snap["mode"] == "default"
            assert snap["scheduler"]["phase"] == "running" and snap["scheduler"]["turn_kind"] == "chat"
            assert snap["scheduler"]["turn_id"] == snapshots[0]["scheduler"]["turn_id"] != ""
            assert snap["diagnostics"]["source"] == "resident"
            history = snap["resident_history"]
            assert history["status"] == "saved" and history["saved_sequence"] > 0, history
            assert history["archive_directory"] == str(root / "data" / "conversation-history")
            assert history["history_partition"] == "message_date" and history["history_timezone"]
            assert "resident_history.metrics" in snap["diagnostics"]["unavailable_sections"]
    finally:
        server.shutdown()
        server.server_close()


def test_installed_discovery_controls_describe_the_frozen_wire_contracts(tmp_path):
    requests = []
    names = ("call_tool", "man_tool", "search_tools")

    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            return _tool_calls_reply("discovery", [
                ("directory", "search_tools", {"domain": "execution"}),
                *((name, "search_tools", {"domain": "execution", "query": name}) for name in names),
                ("nested", "call_tool", {"name": "search_tools", "args": {}}),
            ])
        return _text_reply("done", "Discovered.")

    server, url = _start_model_server(respond)
    try:
        root = tmp_path / "runtime"
        with installed_services(root, url, "checklist", management=True):
            frames = _send_socket_turn(root / "pal.sock", "Inspect discovery controls.")
            assert "Discovered." in str(frames), frames
        assert len(requests) == 2 and requests[0]["tools"] == requests[1]["tools"]
        direct = [tool["function"] for tool in requests[0]["tools"]]
        outputs = {msg["tool_call_id"]: _message_texts({"messages": [msg]})
                   for msg in requests[1]["messages"] if msg["role"] == "tool"}
        aliases = [item["alias"] for item in json.loads(outputs["directory"])["directory"]["tools"]]
        assert "read_tool" not in aliases
        for name in names:
            assert aliases.count(name) == 1
            hit = json.loads(outputs[name])["hits"][0]
            assert hit["alias"] == name and hit["invocation_mode"] == "direct"
            assert [item["parameters"] for item in direct if item["name"] == name] == [hit["input_contract"]]
        assert "unknown_alias" in outputs["nested"] or "invalid_route" in outputs["nested"], outputs["nested"]
    finally:
        server.shutdown()
        server.server_close()


def test_installed_inspect_llm_tracks_committed_catalogue_and_selection(tmp_path):
    import socket
    import sqlite3

    from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync
    from tests.isolated_demo.developer.test_native_bundle_deployment import _insert_endpoint

    requests = []

    def respond(req):
        index = len(requests)
        requests.append(req)
        if index % 2 == 0:
            args = {"all_endpoints": True} if index == 6 else {}
            calls = [(f"snapshot-{index}", "call_tool", {"name": "inspect_llm", "args": args})]
            if index == 8:
                calls.extend([
                    ("other", "call_tool", {"name": "inspect_llm", "args": {"endpoint_id": "fixture-offline"}}),
                    ("missing", "call_tool", {"name": "inspect_llm", "args": {"endpoint_id": "missing"}}),
                    ("conflict", "call_tool", {"name": "inspect_llm", "args": {"endpoint_id": "fixture-offline", "all_endpoints": True}}),
                ])
            if not index:
                calls.append(("bad", "call_tool", {"name": "inspect_llm", "args": {"endpoint": "other"}}))
            return _tool_calls_reply(f"op-{index}", calls)
        return _text_reply(f"done-{index}", "Observed.")

    server, url = _start_model_server(respond)
    try:
        root = tmp_path / "runtime"
        with installed_services(root, url, "checklist", management=True), socket.socket(socket.AF_UNIX) as sock:
            sock.settimeout(20)
            sock.connect(str(root / "pal.sock"))
            with sock.makefile("rb") as stream:
                def send(number, line, *, expect_error=False):
                    sock.sendall(pack_sidecar_message({
                        "type": "user_message", "request_id": f"query-{number}", "text": line, "attachments": [],
                    }))
                    frames = []
                    while True:
                        frame = read_sidecar_message_sync(stream)
                        frames.append(frame)
                        if frame["type"] in {"done", "error", "llm_done"}:
                            break
                    if expect_error:
                        assert frame["type"] == "error", frames
                        error, = json.loads(frame["error_text"])
                        return error
                    if line.startswith("/"):
                        assert frame["type"] == "done", frames
                        return json.loads(frames[0]["text"].splitlines()[0])
                    assert "Observed." in str(frames), frames
                    results = {msg["tool_call_id"]: _message_texts({"messages": [msg]})
                               for msg in requests[-1]["messages"] if msg["role"] == "tool"}
                    if not number:
                        assert "invalid_arguments" in results["bad"]
                    if number == 9:
                        assert "invalid_arguments" in results["missing"] and "invalid_arguments" in results["conflict"]
                        other = json.loads(results["other"])
                        assert [row["endpoint_id"] for row in other["endpoints"]] == ["fixture-offline"]
                        assert other["effective_primary_endpoint_id"] == "mirror-offline"
                    raw = results[f"snapshot-{len(requests) - 2}"]
                    for private in (url, "private-fixture-key", "PAL_SYNTHETIC_HOST_KEY", "base_url", "capabilities_wire"):
                        assert private not in raw
                    return json.loads(raw)

                first = send(0, "Inspect active endpoints.")
                assert first["endpoint_count"] == 1 and first["effective_primary_endpoint_id"] == "fixture-offline"
                assert first["usage"]["request_count"] == 1 and first["usage"]["input_tokens"] == 20, first
                assert first["thinking"]["current"] == "off"
                assert first["endpoints"][0]["context_window"] == 65536
                with sqlite3.connect(root / "pal.sqlite3") as db:
                    _insert_endpoint(db, url, "mirror")
                    db.execute("UPDATE llm_endpoints SET context_window=65536")
                assert send(1, "Check before refresh.")["endpoint_count"] == 1
                with sqlite3.connect(root / "pal.sqlite3") as db:
                    db.execute("UPDATE llm_endpoints SET wire_shape='unknown' WHERE provider='mirror'")
                refused = send(2, "/refresh_llm_endpoints", expect_error=True)
                assert refused["event"] == "model_refresh_failed" and refused["published"] is False
                assert refused["generation"] == 1 and refused["ready"] and refused["refused"] == "mirror-offline"
                retained = send(3, "Inspect after refused refresh.")
                assert retained["endpoint_count"] == 1 and retained["effective_primary_endpoint_id"] == "fixture-offline"
                with sqlite3.connect(root / "pal.sqlite3") as db:
                    db.execute("UPDATE llm_endpoints SET wire_shape='openai_completion' WHERE provider='mirror'")
                assert send(4, "/refresh_llm_endpoints")["ready"]
                refreshed = send(5, "Check enabled endpoints.")
                assert refreshed["endpoint_count"] == 2
                mirror = next(item for item in refreshed["endpoints"] if item["provider"] == "mirror")
                assert mirror["usage"]["status"] == "not_recorded"
                assert send(6, "/model mirror-offline low")["confirmable"]
                assert send(7, "/confirm")["endpoint"] == "mirror-offline"
                assert send(8, "/think high")["level"] == "high"
                last = send(9, "Which endpoint and effort are current?")
                assert last["endpoint_count"] == 2 and len(last["endpoints"]) == 1
                assert last["configured_active_endpoint_id"] == last["effective_primary_endpoint_id"] == "mirror-offline"
                assert last["thinking"] == {
                    "available": True, "current": "high", "requested": "high", "applied": "high",
                    "root_effort": "high", "pending": False,
                }
                assert last["usage"]["request_count"] == 9
                active, = [item for item in last["endpoints"] if item["label"].endswith(" (active)")]
                assert active["endpoint_id"] == "mirror-offline" and active["usage"]["request_count"] == 1
                assert not last["diagnostics"]["partial"]
        assert len(requests) == 10
        assert all(req["tools"] == requests[0]["tools"] for req in requests)
        assert "inspect_llm" not in {tool["function"]["name"] for tool in requests[0]["tools"]}
    finally:
        server.shutdown()
        server.server_close()


@pytest.fixture
def plugin_inspector(tmp_path):
    requests = []
    pending = []

    def respond(req):
        index = len(requests)
        requests.append(req)
        if pending:
            return _tool_calls_reply(f"op-{index}", [(f"inspect-{index}", "call_tool", pending.pop())])
        return _text_reply(f"done-{index}", "Checked.")

    server, url = _start_model_server(respond)
    root = tmp_path / "runtime"
    root.mkdir(mode=0o700)

    def invoke(alias, *, full_receipt=False, **arguments):
        index = len(requests)
        pending.append({"name": alias, "args": arguments})
        frames = _send_socket_turn(root / "pal.sock", "Inspect plugin.", f"plugin-{index}")
        assert "Checked." in str(frames), frames
        msg, = [msg for msg in requests[-1]["messages"] if msg.get("tool_call_id") == f"inspect-{index}"]
        text = _message_texts({"messages": [msg]})
        if alias in {"install_package", "prepare_package", "uninstall_plugin"}:
            # A failed job carries a JSON receipt, recovery instruction and
            # separate model metadata. Check all three before returning the receipt.
            payload, sep, guidance = text.partition("\n\n")
            if sep:
                receipt = json.loads(payload)
                expected = "correct the reported input" if receipt.get("retry") == "correct_input" else "inspect_package_status"
                assert expected in guidance
                assert "Tool result metadata:" not in text
                return text if full_receipt else payload
        return text

    try:
        yield root, url, invoke, requests
    finally:
        server.shutdown()
        server.server_close()


def test_installed_plugin_inspection_tracks_membership_and_retirement(plugin_inspector):
    root, url, invoke, requests = plugin_inspector
    declarations = (("base", []), ("leaf", ["base"]), ("unrelated", []))

    def inspect(**args):
        return json.loads(invoke("inspect_plugin", **args))

    with installed_services(root, url, "base", "leaf", "unrelated", management=True,
                            package_fixture=lambda folder: _install_dependency_fixture(folder, declarations)):
        listing = json.loads(invoke("list_plugins"))["items"]
        assert [(r["source"], r["name"]) for r in listing] == sorted({(r["source"], r["plugin_id"]) for r in listing})
        by_name = {r["plugin_id"]: r for r in listing}
        assert by_name["leaf"]["attached"] and by_name["leaf"]["version"] == "1.0.0"
        summary = inspect()
        assert summary["attached_count"] == sum(r["attached"] for r in listing)
        assert summary["first_party_count"] + summary["third_party_count"] == len(listing)
        assert "unknown_plugin" in invoke("inspect_plugin", name="unknown")
        assert "invalid_arguments" in invoke("inspect_plugin", name="　 ")
        assert "invalid_arguments" in invoke("list_plugins", name="leaf")
        assert '"status":"ok"' in invoke("manage_plugin", name="base", operation="detach")
        suspended = inspect(name=" leaf ")
        assert suspended["enabled"] and not suspended["attached"]
        assert suspended["requires_plugins"] == suspended["suspended_by"] == suspended["blocked_by"] == ["base"]
        assert suspended["generation"] == 0 and suspended["diagnostics"]["partial"]
        assert '"status":"ok"' in invoke("manage_plugin", name="leaf", operation="attach")
        assert '"status":"ok"' in invoke("manage_plugin", name="base", operation="reload")
        restored = inspect(name="leaf")
        assert restored["generation"] > by_name["leaf"]["generation"] > 0
        assert restored["attached"] and not restored["blocked_by"] and not restored["suspended_by"]
        assert inspect(name="unrelated")["generation"] == by_name["unrelated"]["generation"]
        assert '"status":"ok"' in invoke("manage_plugin", name="unrelated", operation="disable")
        disabled = inspect(name="unrelated")
        assert not disabled["enabled"] and not disabled["attached"] and disabled["lifecycle_state"] == "disabled"
        assert '"status":"ok"' in invoke("manage_plugin", name="unrelated", operation="enable")
        enabled = inspect(name="unrelated")
        assert enabled["enabled"] and enabled["attached"] and enabled["generation"] > by_name["unrelated"]["generation"]
        flag = root / "fail-close-leaf"
        flag.touch()
        assert "Blocked by leaf" in invoke("manage_plugin", name="base", operation="detach")
        flag.unlink()
        failed = inspect(name="leaf")
        assert failed["cleanup_pending"] and failed["cleanup_errors"]
        assert failed["lifecycle_state"] == "cleanup_failed" and not failed["attached"]
        assert inspect(name="base")["attached"]
        assert inspect(name=None)["cleanup_pending_count"] == 1
    assert all(req["tools"] == requests[0]["tools"] for req in requests)
    assert not {"list_plugins", "inspect_plugin"} & {t["function"]["name"] for t in requests[0]["tools"]}


def test_package_status_installed_records(plugin_inspector):
    root, url, invoke, requests = plugin_inspector
    alias = "inspect_package_status"
    with installed_services(root, url, "checklist", management=True):
        assert json.loads(invoke(alias)) == {"jobs": [], "items": [], "errors": []}
        jobs = root / "packages/jobs"
        records = jobs.parent / "records"
        jobs.mkdir(parents=True, exist_ok=True)
        records.mkdir(exist_ok=True)
        for i in range(22):
            path = jobs / f"{i:032x}.json"
            path.write_text(json.dumps(dict(job_id=path.stem, status="running" if i == 21 else "ready")))
            os.utime(path, (100 + i, 100 + i))
        latest = json.loads(invoke(alias))["jobs"]
        assert [job["job_id"] for job in latest] == [f"{i:032x}" for i in range(21, 1, -1)]
        assert latest[0]["status"] == "interrupted" and json.loads(path.read_text())["status"] == "running"
        assert json.loads(invoke(alias, job_id="0"*32, wait_ms=5000))["jobs"] == [dict(job_id="0"*32, status="ready")]
        assert json.loads(invoke(alias, job_id="f"*32))["jobs"] == []
        (records / "builtin-checklist.json").write_text(json.dumps({
            "name": "checklist", "nested": [{"password": "private-value", "authorization": "private-value", "traceback": "private-value"}]
        }))
        (records / "plugin-other.json").write_text('{"name":"other"}')
        (records / "broken.json").write_text("{")
        os.mkfifo(records / "fifo.json")
        (records / "link.json").symlink_to(root.parent / "outside")
        (root.parent / "outside").write_text('{"value":"private-value"}')
        raw = invoke(alias, job_id="f"*32)
        assert "private-value" not in raw
        result = json.loads(raw)
        assert [v["name"] for v in result["items"]] == ["checklist", "other"]
        assert result["items"][0]["nested"] == [{"password": "[redacted]", "authorization": "[redacted]"}]
        assert [v["record"] for v in result["errors"]] == ["broken.json", "fifo.json", "link.json"]
        detail = json.loads(invoke("inspect_plugin", name="checklist"))
        assert detail["installation"] == {"items": result["items"][:1], "errors": []}
        assert all(req["tools"] == requests[0]["tools"] for req in requests)


def test_package_status_rejects_invalid_reads(plugin_inspector):
    root, url, invoke, _ = plugin_inspector
    alias = "inspect_package_status"
    with installed_services(root, url, "checklist", management=True):
        for args in (dict(job_id="../outside"), dict(wait_ms=1), dict(wait_ms=-1),
                     dict(job_id="0"*32, wait_ms=5001), dict(wait_ms=True), dict(extra=1)):
            assert "invalid_arguments" in invoke(alias, **args)
        folder = root / "packages/jobs"
        folder.mkdir(parents=True, exist_ok=True)
        path = folder / ("a"*32 + ".json")
        for data in ("{", "{}", json.dumps(dict(job_id="b"*32, status="ready"))):
            path.write_text(data)
            assert "package_operation_failed" in invoke(alias)
        path.unlink()
        path.symlink_to(root.parent / "outside")
        assert "package_operation_failed" in invoke(alias)
        path.unlink()
        folder.rmdir()
        folder.symlink_to(root.parent)
        assert "package_operation_failed" in invoke(alias)


def test_installed_rescan_preserves_live_bindings(plugin_inspector):
    root, url, invoke, requests = plugin_inspector

    def manifest(name, source="_builtin", enabled=True):
        file = root / "plugins" / source / name / "plugin.toml"
        file.parent.mkdir(parents=True)
        file.write_text(f'plugin_id = "{name}"\nentrypoint = "unused"\nversion = "1.0"\n'
                        f'enabled_by_default = {str(enabled).lower()}\nlifecycle_protocol = "raii.v1"\n')
        return file

    def query(alias="rescan_plugins", **kwargs):
        return json.loads(invoke(alias, **kwargs))

    mode = "scan_and_attach_new_first_party"
    with installed_services(root, url, "checklist", management=True):
        for args in ({"mode": "attach"}, {"mode": None}, {"extra": 1}):
            assert "invalid_arguments" in invoke("rescan_plugins", **args)
        before = query("inspect_plugin", name="checklist")
        assert before["attached"]
        assert query()["scan_errors"] == []
        assert query("inspect_plugin", name="checklist")["generation"] == before["generation"]
        assert query("manage_plugin", name="checklist", operation="detach")["status"] == "ok"
        manifest("additional")
        manifest("external", "community")
        assert "unknown_plugin" in invoke("inspect_plugin", name="additional")
        scanned = query()
        assert scanned == {"first_party_discovered": 2, "third_party_discovered": 1, "scan_errors": []}
        assert query("inspect_plugin", name="additional")["lifecycle_state"] == "detached"
        assert query("inspect_plugin", name="external")["source"] == "third_party"
        assert not query("inspect_plugin", name="checklist")["attached"]
        bad = manifest("broken")
        bad.write_text("[")
        failed = invoke("rescan_plugins")
        assert "manifest_syntax" in failed
        health = query("inspect_plugin")
        assert health["scan_status"] == "partial" and health["scan_errors"]
        assert query("inspect_plugin", name="additional")["version"] == "1.0"
        bad.unlink()
        external = root / "plugins/community/external/plugin.toml"
        external.unlink()
        switched = manifest("external")
        assert "plugin_source_changed" in invoke("rescan_plugins")
        assert query("inspect_plugin", name="external")["source"] == "third_party"
        switched.unlink()
        manifest("disabled", enabled=False)
        assert query(mode=mode)["new_first_party_plugins"] == ["disabled"]
        assert query("inspect_plugin", name="disabled")["lifecycle_state"] == "disabled"
        assert not query("inspect_plugin", name="checklist")["attached"]
        manifest("unbound")
        failure = invoke("rescan_plugins", mode=mode)
        assert "attach_errors" in failure and "unbound" in failure
        assert query("inspect_plugin")["scan_status"] == "ok"
        assert query(mode=mode)["new_first_party_plugins"] == []
        assert query("manage_plugin", name="checklist", operation="attach")["status"] == "ok"
        assert query("inspect_plugin", name="checklist")["attached"]
        assert query()["scan_errors"] == []
        assert all(req["tools"] == requests[0]["tools"] for req in requests)


def test_installed_rescan_registers_configured_indirect_services(plugin_inspector):
    root, url, invoke, requests = plugin_inspector
    declarations = (("late", []), ("child", ["late"]), ("manual", []), ("unlisted", []),
                    ("directlate", []), ("wrongversion", []), ("orphan", ["absent"]), ("good", []))
    with installed_services(root, url, "checklist", management=True,
                            package_fixture=lambda folder: _install_dependency_fixture(folder, declarations)):
        config = root / "config/native_tool_providers.json"
        providers = json.loads(config.read_text())

        def install(name, *, configured=True):
            folder = root / "plugins/_builtin" / name
            folder.mkdir()
            src = root / "fixture-site/pal/plugins_builtin" / name / "plugin.toml"
            (folder / "plugin.toml").write_bytes(src.read_bytes())
            if configured:
                providers["providers"][name] = {"residency": "resident"}
                config.write_text(json.dumps(providers))

        def change(name, operation):
            reply = json.loads(invoke("manage_plugin", name=name, operation=operation))
            assert reply["status"] == "ok", reply

        install("child")
        install("late")
        mode = "scan_and_attach_new_first_party"
        body = json.loads(invoke("rescan_plugins", mode=mode))
        assert body["attach_errors"] == {}, body
        assert body["attached_new_first_party_plugins"] == ["late", "child"]
        assert (root / "order.txt").read_text().splitlines() == ["+late", "+child"]
        malformed = root / "invalid-outcome"
        malformed.touch()
        assert "invalid_tool_outcome" in invoke("read_child")
        malformed.unlink()
        assert invoke("read_child") == "child"
        change("late", "detach")
        assert not json.loads(invoke("inspect_plugin", name="child"))["attached"]
        change("late", "attach")
        assert json.loads(invoke("inspect_plugin", name="child"))["attached"]
        change("child", "reload")
        install("manual")
        assert json.loads(invoke("rescan_plugins"))["scan_errors"] == []
        assert "+manual" not in (root / "order.txt").read_text()
        change("manual", "attach")
        assert "+manual" in (root / "order.txt").read_text()
        install("unlisted", configured=False)
        rejected = invoke("rescan_plugins", mode=mode)
        assert "attach_errors" in rejected and "unlisted" in rejected
        assert "+unlisted" not in (root / "order.txt").read_text()
        install("wrongversion")
        stale = root / "plugins/_builtin/wrongversion/plugin.toml"
        stale.write_text(stale.read_text().replace("1.0.0", "2.0.0"))
        install("directlate")
        direct = root / "fixture-site/pal/plugins_builtin/directlate/native_tools.py"
        direct.write_text(direct.read_text().replace('mode="indirect"', 'mode="direct"'))
        from tests.native_service_fixture import render_probe
        render_probe(root, "directlate")
        install("orphan")
        install("good")
        mixed = invoke("rescan_plugins", mode=mode)
        assert all(name in mixed for name in ("wrongversion", "directlate", "orphan", "good")), mixed
        for name in ("directlate", "wrongversion", "orphan"):
            assert not json.loads(invoke("inspect_plugin", name=name))["attached"]
        log = (root / "order.txt").read_text().splitlines()
        assert "+wrongversion" not in log and "+orphan" not in log
        assert "+directlate" not in log  # Frozen surface checked before starting a process.
        assert invoke("read_good") == "good"
        assert all(req["tools"] == requests[0]["tools"] for req in requests)


def test_rescan_requires_management_provider(plugin_inspector):
    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "checklist"):
        response = invoke("rescan_plugins")
        assert "invalid_route" in response or "unknown_alias" in response, response


def test_package_prepare_requires_management_provider(plugin_inspector):
    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "checklist"):
        response = invoke("prepare_package", name="checklist", kind="builtin")
        assert "invalid_route" in response or "unknown_alias" in response, response
        assert not list((root / "packages/jobs").glob("*.json"))


def test_installed_package_prepare_receipts(plugin_inspector):
    root, url, invoke, requests = plugin_inspector
    with installed_services(root, url, "checklist", management=True):
        for args in ({}, dict(name="../invalid"), dict(name="checklist", kind="other"),
                     dict(name="checklist", wait_ms=True), dict(name="checklist", wait_ms=5001),
                     dict(name="checklist", extra=True)):
            assert "invalid_arguments" in invoke("prepare_package", **args)
        assert not list((root / "packages/jobs").glob("*.json"))
        ready = json.loads(invoke("prepare_package", name="checklist", kind="builtin", wait_ms=5000))
        assert ready["status"] == "ready" and ready["notification"] == "not_needed"
        assert ready["result"]["verify_result"] == {"ok": True, "skipped": True}
        status = json.loads(invoke("inspect_package_status", job_id=ready["job_id"]))
        assert status["jobs"] == [ready]
        failed = invoke("prepare_package", name="missing", kind="provider")
        assert "Package has no installation record" in failed and "reconcile_first" in failed
        assert all(req["tools"] == requests[0]["tools"] for req in requests)
        assert "prepare_package" not in {tool["function"]["name"] for tool in requests[0]["tools"]}


def test_installed_package_prepare_notifies_original_session(tmp_path):
    import fcntl
    import socket

    from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync

    requests = []
    closed = {}

    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            args = {"name": "checklist", "kind": "builtin", "wait_ms": 0}
            return _tool_calls_reply("begin", [("prepare", "call_tool", {"name": "prepare_package", "args": args})])
        return _text_reply(f"done-{len(requests)}", "Completed." if len(requests) == 4 else "Accepted.")

    def send(peer, request):
        peer.sendall(pack_sidecar_message({"type": "user_message", "request_id": request, "text": "Check.", "attachments": []}))

    def receive(stream):
        frames = []
        while True:
            frame = read_sidecar_message_sync(stream)
            frames.append(frame)
            if frame["type"] in {"done", "llm_done", "error"}:
                return frames

    root = tmp_path / "runtime"
    root.mkdir(mode=0o700)
    server, url = _start_model_server(respond)
    try:
        with installed_services(root, url, "checklist", management=True, closed_event=closed):
            (root / "packages").mkdir(exist_ok=True)
            with (root / "packages/.install.lock").open("a") as lock, socket.socket(socket.AF_UNIX) as first:
                fcntl.flock(lock, fcntl.LOCK_EX)
                first.settimeout(15)
                first.connect(str(root / "pal.sock"))
                with first.makefile("rb") as stream:
                    send(first, "original-request")
                    assert "Accepted." in str(receive(stream))
                    tool, = [m for m in requests[1]["messages"] if m.get("tool_call_id") == "prepare"]
                    handle = json.loads(_message_texts({"messages": [tool]}))
                    assert handle["status"] == "running" and handle["notification"] == "scheduled"
                    with socket.socket(socket.AF_UNIX) as other:
                        other.settimeout(15)
                        other.connect(str(root / "pal.sock"))
                        send(other, "later-request")
                        with other.makefile("rb") as second:
                            assert "Accepted." in str(receive(second))
                            fcntl.flock(lock, fcntl.LOCK_UN)
                            reply = receive(stream)
                            assert "Completed." in str(reply)
                            assert reply[-1]["request_id"].startswith("task-notification:")
                            other.setblocking(False)
                            with pytest.raises(BlockingIOError):
                                other.recv(1)
        assert len(requests) == 4
        text = _message_texts(requests[-1])
        assert text.count("Background package operation completed") == 1 and handle["job_id"] in text
        assert "original-request" not in text and "later-request" not in text
        assert closed["observation_completed"] == 1 and not closed["observation_failed"]
        assert not closed["delivery_failed"]
    finally:
        server.shutdown()
        server.server_close()


def test_installed_package_prepare_shutdown_joins_lock_wait(plugin_inspector):
    import fcntl

    root, url, invoke, _ = plugin_inspector
    folder = root / "packages"
    folder.mkdir(exist_ok=True)
    with (folder / ".install.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        with installed_services(root, url, "checklist", management=True):
            handle = json.loads(invoke("prepare_package", name="checklist", wait_ms=5))
            assert handle["status"] == "running" and handle["notification"] == "scheduled"
            busy = json.loads(invoke("prepare_package", name="checklist", wait_ms=0))
            assert busy["effect"] == "not_started" and busy["retry"] == "reconcile_first"
            assert "already running" in busy["error"]
        job, = (folder / "jobs").glob("*.json")
        receipt = json.loads(job.read_text())
        assert receipt["job_id"] == handle["job_id"] and receipt["status"] == "failed"
        assert receipt["notification"] == "failed"
        assert not (folder / "records/builtin-checklist.json").exists()


def test_installed_package_prepare_validates_cached_bytes(plugin_inspector):
    import hashlib
    import zipfile

    from tests.isolated_demo.developer.test_native_package_artifact import make_archive

    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "checklist", management=True):
        archive = make_archive(root)
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        cached = root / "packages/artifacts" / digest
        with zipfile.ZipFile(archive) as package:
            package.extractall(cached)
        record = root / "packages/records/plugin-demo.json"
        record.parent.mkdir(parents=True, exist_ok=True)
        original = json.dumps(dict(id="demo", kind="plugin", status="ready", artifact=str(cached), sha256=digest))
        record.write_text(original)
        (cached / "hooks.py").write_text("changed")
        result = json.loads(invoke("prepare_package", name="demo", wait_ms=5000))
        assert result["status"] == "failed" and result["error"] == "Package file checksums do not match"
        assert record.read_text() == original
        assert not (root / "plugins/community/demo").exists()


@pytest.mark.parametrize("kind", ["plugin", "provider"])
def test_installed_package_prepare_publishes_and_rolls_back_through_host(plugin_inspector, kind):
    import hashlib
    import zipfile

    from tests.isolated_demo.developer.test_native_package_artifact import make_archive

    root, url, invoke, _ = plugin_inspector
    target = root / ("plugins/community/demo" if kind == "plugin" else "channel/providers/demo")
    record = root / f"packages/records/{kind}-demo.json"

    def stage(enabled):
        def change(payload, manifest):
            del payload["hooks.py"]
            manifest["hooks"] = None
            payload[f"host/{kind}.toml"] += f"enabled_by_default={str(enabled).lower()}\n".encode()
        archive = make_archive(root, provider=kind == "provider", change=change)
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        cached = root / "packages/artifacts" / digest
        with zipfile.ZipFile(archive) as package:
            package.extractall(cached)
        record.parent.mkdir(parents=True, exist_ok=True)
        record.write_text(json.dumps(dict(id="demo", kind=kind, status="ready", artifact=str(cached), sha256=digest)))
        return digest

    with installed_services(root, url, "checklist", management=True):
        stage(True)
        result = json.loads(invoke("prepare_package", name="demo", kind=kind, wait_ms=5000))
        assert result["status"] == "failed", result
        assert "no registered runtime binding" in result["error"]
        assert not target.exists()
        assert json.loads(record.read_text())["status"] == "failed"
        assert "demo" not in {item["plugin_id"] for item in json.loads(invoke("list_plugins"))["items"]}
        digest = stage(False)
        result = json.loads(invoke("prepare_package", name="demo", kind=kind, wait_ms=5000))
        assert result["status"] == "ready", result
        assert json.loads(record.read_text())["activation"] == "installed_inactive"
        assert json.loads((target / ".pal-package.json").read_text())["sha256"] == digest
        if kind == "plugin":
            assert "demo" in {item["plugin_id"] for item in json.loads(invoke("list_plugins"))["items"]}
        original = target / "original"
        original.touch()
        stage(True)
        result = json.loads(invoke("prepare_package", name="demo", kind=kind, wait_ms=5000))
        assert result["status"] == "ready" and not original.exists()
        assert json.loads(record.read_text())["activation"] == "installed_inactive"
        backup, = (root / "packages/previous" / kind / "demo").iterdir()
        assert (backup / "original").is_file()


@pytest.mark.parametrize("operation", ["install_package", "prepare_package"])
def test_installed_package_prepare_replaces_active_provider_and_restores_on_failure(plugin_inspector, operation):
    import hashlib
    import zipfile

    from tests.isolated_demo.developer.test_native_package_artifact import make_archive
    from tests.test_native_channel_management import _providers

    root, url, invoke, requests = plugin_inspector
    target = root / "channel/providers/fixture-provider"
    trace = root / "trace"

    def prepare(revision):
        def change(payload, manifest):
            payload.clear()
            payload["host/provider.toml"] = (target / "provider.toml").read_bytes()
            payload["host/native_physical.py"] = (target / "native_physical.py").read_bytes().replace(
                b'(self.root / "reject").exists()', b'revision == "partial"'
            )
            payload["host/not_an_importable_fixture_entrypoint.py"] = b"# legacy entrypoint\n"
            payload["host/revision.py"] = revision
            for name in ("sidecar.json", "channel_host.py"):
                payload[f"host/{name}"] = (target / name).read_bytes()
            manifest.update(id="fixture-provider", version="1.0.0", hooks=None)
        archive = make_archive(root, provider=True, change=change)
        if operation == "install_package":
            return json.loads(invoke(operation, path=str(archive), wait_ms=5000))
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        cached = root / "packages/artifacts" / digest
        with zipfile.ZipFile(archive) as package:
            package.extractall(cached)
        record = root / "packages/records/provider-fixture-provider.json"
        record.parent.mkdir(parents=True, exist_ok=True)
        record.write_text(json.dumps(dict(id="fixture-provider", kind="provider", status="ready",
                                          artifact=str(cached), sha256=digest)))
        return json.loads(invoke("prepare_package", name="fixture-provider", kind="provider", wait_ms=5000))

    def check(*events):
        assert sorted(trace.read_text().splitlines()) == sorted(
            f"{action} {name} {version}" for action, version in events for name in ("first", "second"))
        trace.write_text("")

    with installed_services(root, url, "checklist", management=True, channel_fixture=_providers):
        check(("start", "old"))
        result = prepare(b'revision = "updated"\n')
        assert result["status"] == "ready", result
        check(("stop", "old"), ("start", "updated"))
        result = prepare(b'revision = "partial"\n')
        assert result["status"] == "failed", result
        check(("stop", "updated"), ("start", "partial"), ("stop", "partial"), ("start", "updated"))
        result = prepare(b'raise ValueError("invalid provider")\n')
        assert result["status"] == "failed", result
        check(("stop", "updated"), ("start", "updated"))
        assert (target / "revision.py").read_bytes() == b'revision = "updated"\n'
        assert '"attached":true' in invoke("manage_plugin", name="fixture-provider", operation="attach")
        check()
        assert all(req["tools"] == requests[0]["tools"] for req in requests)


@pytest.mark.parametrize("kind", ["plugin", "provider"])
def test_installed_install_package_publishes_inactive_generation(plugin_inspector, kind):
    from tests.isolated_demo.developer.test_native_package_artifact import make_archive

    root, url, invoke, requests = plugin_inspector
    target = root / ("plugins/community/demo" if kind == "plugin" else "channel/providers/demo")

    def change(payload, manifest):
        del payload["hooks.py"]
        manifest["hooks"] = None
        payload[f"host/{kind}.toml"] += b"enabled_by_default=false\n"

    archive = make_archive(root, provider=kind == "provider", change=change)
    with installed_services(root, url, "checklist", management=True):
        for args in ({"name": "demo"}, {"path": ""}, {"path": str(archive), "kind": kind},
                     {"path": str(archive), "wait_ms": 5001}):
            assert "invalid_arguments" in invoke("install_package", **args)
        assert not target.exists()
        receipt = json.loads(invoke("install_package", path=str(archive), wait_ms=5000))
        assert receipt["operation"] == "install" and receipt["status"] == "ready", receipt
        assert json.loads((target / ".pal-package.json").read_text())["id"] == "demo"
        archive.unlink()
        repaired = json.loads(invoke("prepare_package", name="demo", kind=kind, wait_ms=5000))
        assert repaired["status"] == "ready"
        assert json.loads((root / f"packages/records/{kind}-demo.json").read_text())["activation"] == "installed_inactive"
        assert all(req["tools"] == requests[0]["tools"] for req in requests)


def _uninstall_fixture(root, paths=None):
    target = root / "plugins/community/demo"
    target.mkdir(parents=True, exist_ok=True)
    manifest = 'plugin_id="demo"\nversion="1"\nentrypoint="demo"\nlifecycle_protocol="raii.v1"\nenabled_by_default=false\n'
    if paths is not None:
        manifest += f"[uninstall]\ndata_paths={json.dumps(paths)}\n"
    (target / "plugin.toml").write_text(manifest)
    (target / "old").write_text("retained")
    return target


def test_native_uninstall_retention_and_explicit_purge(plugin_inspector):
    import sqlite3

    root, url, invoke, requests = plugin_inspector
    with installed_services(root, url, "checklist", management=True):
        target = _uninstall_fixture(root, ["data/demo"])
        data = root / "data/demo"
        data.mkdir(parents=True)
        (data / "prefs").write_text("mine")
        env = root / "packages/environments/plugin/demo/env"
        env.mkdir(parents=True)
        records = root / "packages/records"
        records.mkdir(parents=True, exist_ok=True)
        (records / "plugin-other.json").write_text(json.dumps(dict(id="other", environment=str(env))))
        with sqlite3.connect(root / "pal.sqlite3") as db:
            db.execute("""CREATE TABLE IF NOT EXISTS plugin_bundles (
                plugin_id TEXT PRIMARY KEY NOT NULL, entrypoint TEXT NOT NULL,
                version TEXT NOT NULL, filesystem_path TEXT NOT NULL,
                enabled INTEGER NOT NULL, attached INTEGER NOT NULL,
                config_blob JSON NOT NULL, last_load_status TEXT NOT NULL,
                last_error TEXT, created_at TEXT NOT NULL, updated_at TEXT NOT NULL)""")
            db.execute("""INSERT INTO plugin_bundles VALUES ('demo','demo','1',?,0,0,'{"custom":1}',
                        'disabled',NULL,'created','updated')""", (str(target),))
        invoke("rescan_plugins")
        assert "demo" in {row["name"] for row in json.loads(invoke("list_plugins"))["items"]}
        receipt = json.loads(invoke("uninstall_plugin", name="demo", wait_ms=5000))
        assert receipt["status"] == "ready", receipt
        record = json.loads((records / "plugin-demo.json").read_text())
        assert record["status"] == "uninstalled" and record["data_retained"]
        retired = Path(record["retired_path"])
        assert not target.exists() and (retired / "old").read_text() == "retained"
        assert (data / "prefs").is_file()
        assert "demo" not in {row["name"] for row in json.loads(invoke("list_plugins"))["items"]}
        with sqlite3.connect(root / "pal.sqlite3") as db:
            assert not db.execute("SELECT * FROM plugin_bundles WHERE plugin_id='demo'").fetchall()
            retained, = db.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='plugin.retained:demo'").fetchone()
            assert json.loads(retained) == dict(enabled=False, config={"custom": 1})
        assert json.loads(invoke("prepare_package", name="demo", wait_ms=5000))["status"] == "failed"
        again = json.loads(invoke("uninstall_plugin", name="demo", wait_ms=5000))
        assert again["result"]["operation_id"] == record["operation_id"]
        purged = json.loads(invoke("uninstall_plugin", name="demo", purge_data=True, wait_ms=5000))
        assert purged["status"] == "ready" and purged["result"]["data_purged"], purged
        assert not data.exists() and not retired.exists() and env.is_dir()
        with sqlite3.connect(root / "pal.sqlite3") as db:
            assert not db.execute("SELECT 1 FROM pal_runtime_settings WHERE setting_key='plugin.retained:demo'").fetchall()
        assert all(req["tools"] == requests[0]["tools"] for req in requests)


def test_native_uninstall_refuses_unsafe_ownership_before_detach(plugin_inspector):
    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "checklist", management=True):
        records = root / "packages/records"
        records.mkdir(parents=True, exist_ok=True)
        (records / "plugin-other.json").write_text(json.dumps(dict(id="other", data_paths=["data/shared/sub"])))
        (root / "data").mkdir(exist_ok=True)
        (root / "data/link").symlink_to(root)
        for paths in (None, ["data/Core"], ["data/Shared"], ["data/core"], ["data/../other"], ["data/link"], ["data/shared"], ["data/shared/sub/child"]):
            target = _uninstall_fixture(root, paths)
            result = json.loads(invoke("uninstall_plugin", name="demo", purge_data=True, wait_ms=5000))
            assert result["status"] == "failed", (paths, result)
            assert target.is_dir() and not (records / "plugin-demo.json").exists()
        assert "invalid_arguments" in invoke("uninstall_plugin", name="demo", purge_data="true")
        assert "invalid_arguments" in invoke("uninstall_plugin", name="../demo")
        assert json.loads(invoke("uninstall_plugin", name="checklist", wait_ms=5000))["status"] == "failed"
        assert json.loads(invoke("uninstall_plugin", name="absent", wait_ms=5000))["result"]["already_uninstalled"]


def test_native_uninstall_retries_interrupted_purge(plugin_inspector):
    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "checklist", management=True):
        target = _uninstall_fixture(root, ["data/demo"])
        data = root / "data/demo"
        data.mkdir(parents=True)
        env = root / "packages/environments/plugin"
        env.mkdir(parents=True)
        (env / "demo").symlink_to(root)
        failure = json.loads(invoke("uninstall_plugin", name="demo", purge_data=True, wait_ms=5000))
        assert failure["status"] == "failed", failure
        journal = root / "packages/records/plugin-demo.json"
        prior = json.loads(journal.read_text())
        assert prior["status"] == "cleanup_failed" and prior["stage"] == "purging"
        assert not target.exists() and not data.exists() and root.is_dir()
        (env / "demo").unlink()
        again = json.loads(invoke("uninstall_plugin", name="demo", wait_ms=5000))
        assert again["status"] == "ready", again
        after = json.loads(journal.read_text())
        assert after["operation_id"] == prior["operation_id"] and after["data_purged"]
        assert "pending_cleanup" not in after


def test_native_uninstall_rejects_stale_recovery(plugin_inspector):
    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "checklist", management=True):
        _uninstall_fixture(root, ["data/demo"])
        data = root / "data/demo"
        data.mkdir(parents=True)
        receipt = json.loads(invoke("uninstall_plugin", name="demo", wait_ms=5000))
        assert receipt["status"] == "ready"
        journal = root / "packages/records/plugin-demo.json"
        original = json.loads(journal.read_text())
        assert original["operation_id"] != receipt["job_id"]
        for change in (dict(retired_path=str(root)), dict(stage=7), dict(purge_data="true")):
            journal.write_text(json.dumps(original | change))
            attempt = json.loads(invoke("uninstall_plugin", name="demo", purge_data=True, wait_ms=5000))
            assert attempt["status"] == "failed"
            assert data.exists() and json.loads(journal.read_text()) == original | change
        journal.write_text(json.dumps(original))
        new = _uninstall_fixture(root, ["data/demo"])
        attempt = json.loads(invoke("uninstall_plugin", name="demo", purge_data=True, wait_ms=5000))
        assert attempt["status"] == "failed"
        assert data.exists() and new.exists() and Path(original["retired_path"]).exists()


@pytest.mark.parametrize("version", [None, 2])
def test_incompatible_tool_api_isolated_before_start(plugin_inspector, version):
    root, url, invoke, _ = plugin_inspector
    declarations = (("base", []), ("leaf", ["base"]), ("unrelated", []))

    def incompatible(runtime, _):
        path = runtime / "fixture-site/pal/plugins_builtin/base/sidecar.json"
        spec = json.loads(path.read_text())
        assert spec.pop("tool_result_api") == 3
        if version is not None:
            spec["tool_result_api"] = version
        path.write_text(json.dumps(spec))

    diagnostics = []
    with installed_services(root, url, "base", "leaf", "unrelated", management=True,
                            package_fixture=lambda folder: _install_dependency_fixture(folder, declarations),
                            channel_fixture=incompatible, diagnostics=diagnostics):
        listing = json.loads(invoke("list_plugins"))["items"]
        mounted = {item["name"]: item["attached"] for item in listing}
        assert mounted["unrelated"] and not mounted["base"] and not mounted["leaf"]
        assert (root / "order.txt").read_text().splitlines() == ["+unrelated"]
    assert "requires tool_result_api 3" in diagnostics[0]


def test_public_meta_utf8_budget_preserves_effect_and_body(plugin_inspector):
    root, url, invoke, _ = plugin_inspector

    def setup(folder):
        _install_dependency_fixture(folder, [("sample", [])])
        path = folder / "sample/native_tools.py"
        source = path.read_text().replace('FacetToolOutcome(True, name)', '''FacetToolOutcome(
            False, "kept-body", meta="大" * 5500,
            receipt=FacetReceipt("failed", EffectOutcome.APPLIED, RetryDirective.DO_NOT_RETRY),
            model_metadata={"recovery": "Inspect the result."})''')
        path.write_text("from pal.execution.native_tool_facet import FacetReceipt, EffectOutcome, RetryDirective\n" + source)

    with installed_services(root, url, "sample", management=True, package_fixture=setup):
        text = invoke("read_sample")
        assert text.startswith("kept-body") and "[tool_meta_limit]" in text, text
        assert "took effect" in text and "Do not retry" in text
        assert "大" not in text


@pytest.mark.parametrize("fault", [
    "toml", "checklist", "cache_reminder", "unknown-interface", "empty-interface", "ambiguous",
    "descriptor", "dependency", "entry",
])
def test_installed_device_fault_is_local_and_visible(plugin_inspector, fault):
    from tests.test_native_observer_lifecycle import install
    root, url, invoke, _ = plugin_inspector
    observers = install(root)
    directory = root / "plugins/community/panel"
    manifest = directory / "plugin.toml"
    original = manifest.read_text()
    if fault == "toml":
        manifest.write_text('plugin_id="untrusted"\nsecret = "must-not-leak"\nmodule_id=[')
    elif fault in {"checklist", "cache_reminder"}:
        manifest.write_text(original.replace('module_id = "panel"', f'module_id = "{fault}"'))
    elif fault in {"unknown-interface", "empty-interface", "ambiguous"}:
        interfaces = {"unknown-interface": ["broken.v2"], "empty-interface": [],
                      "ambiguous": ["observer.v1", "execution.v1"]}[fault]
        manifest.write_text(original + "\n[device]\ninterfaces=" + json.dumps(interfaces))
    elif fault == "descriptor":
        (directory / "sidecar.py").write_text("raise AssertionError")
        (directory / "sidecar.json").write_text("{")
    elif fault == "entry":
        (directory / "sidecar.py").mkdir()
    else:
        manifest.write_text(original.replace("requires_plugins = []", 'requires_plugins = ["absent"]'))
    with installed_services(root, url, "checklist", management=True, observation_plugins=observers):
        def read(tool, **args):
            return json.loads(invoke(tool, **args).partition("\n\n")[0])

        listed = read("list_plugins")
        assert "must-not-leak" not in str(listed) and "untrusted" not in str(listed)
        assert read("inspect_plugin", name="checklist")["available"]
        assert not (root / "sidecars/panel/audit").exists()
        if fault in {"descriptor", "dependency", "entry"}:
            item = read("inspect_plugin", name="panel")
            assert item["present"] and not item["available"]
            if fault == "dependency":
                assert item["blocked_by"] == ["absent"]
            else:
                assert item["load_error"]
            return
        slot = "@plugins/community/panel"
        item = read("inspect_plugin", name=slot)
        assert item["display_name"] == "Unknown Plugin" and item["plugin_id"] is None
        assert item["present"] and not item["available"] and not item["attached"]
        assert read("inspect_plugin")["scan_status"] == "partial"
        assert read("manage_plugin", name=slot, operation="reload")["status"] == "error"
        assert not (root / "sidecars/panel/audit").exists()
        if fault == "toml":
            for replacement in (original.replace('plugin_id = "panel"', 'plugin_id = "other"'),
                                original.replace("enabled_by_default = true", "enabled_by_default = false")):
                manifest.write_text(replacement)
                assert read("manage_plugin", name=slot, operation="reload")["status"] == "error"
                assert not (root / "sidecars/panel/audit").exists()
        manifest.write_text(original)
        repaired = read("manage_plugin", name=slot, operation="reload")
        assert repaired["attached"] and repaired["status"] == "ok"
        assert read("inspect_plugin", name="panel")["available"]
        assert slot not in str(read("list_plugins"))


@pytest.mark.parametrize("fault", ["toml", "sidecar", "handshake"])
def test_observer_reload_rejection_preserves_live_instance(plugin_inspector, fault):
    from tests.test_native_observer_lifecycle import install
    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, management=True, observation_plugins=install(root)):
        before = json.loads(invoke("inspect_plugin", name="panel"))
        if fault == "handshake":
            (root / "sidecars/panel/refuse").touch()
        else:
            path = root / "plugins/community/panel" / ("plugin.toml" if fault == "toml" else "sidecar.json")
            path.write_text("[")
        result = invoke("manage_plugin", name="panel", operation="reload")
        receipt = json.loads(result.partition("\n\n")[0])
        assert receipt["status"] == "error" and receipt["attached"], receipt
        assert not receipt["logical_unload_committed"]
        after = json.loads(invoke("inspect_plugin", name="panel"))
        assert after["generation"] == before["generation"] and after["available"]
        assert (root / "sidecars/panel/audit").read_text().count("callback turn.start") >= 3
        if fault == "toml":
            assert "manifest_syntax" in invoke("rescan_plugins")
            rows = json.loads(invoke("list_plugins"))["items"]
            assert [r["name"] for r in rows if r["name"].endswith("panel")] == ["panel"]
            active = json.loads(invoke("inspect_plugin", name="panel"))
            assert active["available"] and active["generation"] == before["generation"]
            assert active["disk_error"]["code"] == "manifest_syntax"
