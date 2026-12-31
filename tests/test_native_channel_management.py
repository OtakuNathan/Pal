"""Live provider replacement through installed Pal, its socket and a local model."""
import asyncio
import json
from pathlib import Path
import sqlite3
import tempfile
import time

import pytest

from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.isolated_demo.developer.test_native_python_channel import _runtime_provider_manifest
from tests.native_service_fixture import installed_services
from tests.test_native_plugin_management import plugin_inspector  # noqa: F401


def test_socket_control_cards_keep_machine_transcripts(tmp_path):
    with installed_services(tmp_path, "http://127.0.0.1:1", "checklist"):
        for command, event, title in (
            ("/status", "status", "Pal status"),
            ("/model", "models", "# Model"),
            ("/control", "control_panel", "Pal Control Panel"),
            ("/think", "effort_view", "Thinking level"),
        ):
            frames = _send_socket_turn(tmp_path / "pal.sock", command, command[1:])
            card, = [frame for frame in frames if frame["type"] == "text_delta"]
            assert json.loads(card["text"])["event"] == event
            assert title in card["text_display"] and '"event":' not in card["text_display"]
            assert frames[-1]["type"] == "done"


def test_tty_control_panel_returns_and_consumes_choices(tmp_path):
    from itertools import count
    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.tty.interactions import TtyInteraction
    from pal.tty.render import choice_prompt
    from pal.tty.session import SocketSession

    async def exercise():
        reader, writer = await asyncio.open_unix_connection(tmp_path / "pal.sock")
        ids = count(1)
        session = SocketSession(reader, writer, read_socket_message, lambda: str(next(ids)), control_cards=True)

        async def result(request):
            frames = [frame async for frame in session.stream_response(request)]
            return frames[0]

        async def choose(frame, label):
            card = TtyInteraction.from_payload(frame)
            assert card is not None
            button, = [option for option in card.options if option.label == label]
            return await result(await session.send_interaction_result(
                interaction_id=card.interaction_id, button_token=button.token, interaction_kind=card.interaction_kind,
            ))

        try:
            panel = await result(await session.send("/control"))
            prompt = choice_prompt(TtyInteraction.from_payload(panel))
            assert "Pal Control Panel" in prompt and "/btw <question>" in prompt and "**" not in prompt
            for label in ("Log", "Model", "Think"):
                submenu = await choose(panel, label)
                panel = await choose(submenu, "Back")
                assert panel["interaction"]["interaction_kind"] == "control_panel"
            status = await choose(panel, "Pal Status")
            assert "Pal status" in status["text_display"] and json.loads(status["text"])["event"] == "status"
            assert (await choose(panel, "Pal Status"))["type"] == "error"
            reset = await choose(await result(await session.send("/control")), "Reset Memory")
            assert "cancelled" in (await choose(reset, "Cancel"))["text_display"].lower()
        finally:
            await session.aclose()

    with installed_services(tmp_path, "http://127.0.0.1:1", "checklist"):
        asyncio.run(asyncio.wait_for(exercise(), timeout=10))


def _providers(root, conn):
    folder = _runtime_provider_manifest(root, module="pal.channel.native_installed_provider").parent
    for name in ("first", "second"):
        conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                     (name, "fixture_provider", "binding-" + name, 1, None, None, 0, 1, 0, 0,
                      0, '{}', '{}', "created", "original", None))
    (folder / "revision.py").write_text('revision = "old"\n')
    (folder / "native_physical.py").write_text('''import asyncio
from pal.channel.native_physical_provider import PhysicalRegistration
from pal.foundation import EventEnvelope
from pal.shared.agent_io import ChannelEnvelope, EndpointConfig, ResponseHandle
from pal.shared.enums import EventKind, SourceKind
from .revision import revision


class Provider:
    def __init__(self, binding, offer):
        self.binding = binding
        from pathlib import Path
        # Synthetic signals are test-harness files, separate from private channel state.
        self.root = Path(__file__).resolve().parents[3]
        self.offer = offer

    def trace(self, event):
        with (self.root / "trace").open("a") as log:
            print(event, self.binding.endpoint, revision, file=log)

    async def start(self):
        self.trace("start")
        name = self.binding.endpoint
        if name == "second" and (self.root / "reject").exists():
            raise ValueError("registration rejected")
        if name == "second" and (self.root / "self").exists():
            self.ask("Please reload")
        if name == "first" and (self.root / "emit").exists():
            self.ask((self.root / "emit").read_text())
        if name == "first" and (self.root / "self").exists():
            self.later = asyncio.create_task(self.followup())

        if name == "first" and (self.root / "deferred").exists():
            self.later = asyncio.create_task(self.followup((self.root / "deferred").read_text()))

    async def followup(self, text="/status"):
        while not (self.root / "ask").exists():
            await asyncio.sleep(.01)
        self.ask(text)

    def ask(self, text):
        name = self.binding.endpoint
        envelope = ChannelEnvelope(
            event=EventEnvelope(event_kind=EventKind.USER_MESSAGE, source_kind=SourceKind.CHANNEL,
                                payload={"text":text}, correlation_id="same-request"),
            endpoint=EndpointConfig(name, "fixture_provider", "binding-" + name),
            response_handle=ResponseHandle(name, {"peer":"private-target"}))
        assert self.offer(envelope, "actor", text)

    async def render(self, handle, frames, kind):
        if kind == "terminal":
            assert handle.reply_target == {"peer":"private-target"}
            (self.root / "reply").write_text("".join(f[1] for f in frames if f[0] == "text"))
            self.trace("reply")

    async def quiesce(self):
        pass

    async def stop(self):
        self.trace("stop")

def native_registration():
    return PhysicalRegistration("fixture-provider", "1.0.0", ("fixture_provider",), Provider)
''')


@pytest.mark.parametrize("persistent", [False, True])
def test_installed_live_channel_management(persistent):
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
            trace = root / "trace"

            def manage(operation, *, ok=True, name="fixture-provider"):
                n = len(requests)
                pending.append(dict(name=name, operation=operation))
                frames = _send_socket_turn(root / "pal.sock", "Change provider", f"change-{n}")
                assert "Checked." in "".join(f.get("text") or "" for f in frames), frames
                result = next(m for m in requests[n+1]["messages"] if m.get("tool_call_id") == f"call{n}")
                text = _message_texts({"messages": [result]})
                assert ('"status":"ok"' if ok else '"status":"error"') in text, text
                return text

            def check(*events):
                assert sorted(trace.read_text().splitlines()) == sorted(
                    f"{action} {name} {version}" for action, version in events for name in ("first", "second"))
                trace.write_text("")

            with installed_services(root, url, "checklist", management=True, channel_fixture=_providers):
                check(("start", "old"))
                revision = root / "channel/providers/fixture-provider/revision.py"
                for filename in ["provider.toml", "sidecar.json"]:
                    path = revision.with_name(filename)
                    previous = path.read_bytes()
                    path.write_text("[")
                    failure = manage("reload", ok=False)
                    assert '"attached":true' in failure and '"logical_unload_committed":false' in failure, failure
                    check()
                    path.write_bytes(previous)
                if persistent:
                    result = manage("disable")
                    assert '"enabled":false' in result and '"attached":false' in result, result
                    check(("stop", "old"))
                else:
                    revision.write_text('revision = "new"\n')
                    assert '"attached":true' in manage("attach")
                    check()
                    assert '"logical_unload_committed":true' in manage("reload")
                    check(("stop", "old"), ("start", "new"))
                    assert '"attached":false' in manage("detach")
                    check(("stop", "new"))
                    manage("detach")
                    check()
                    manage("attach")
                    check(("start", "new"))
                    (root / "reject").touch()
                    failure = manage("reload", ok=False)
                    assert '"attached":false' in failure and '"logical_unload_committed":true' in failure, failure
                    check(("stop", "new"), ("start", "new"), ("stop", "new"))
                    (root / "reject").unlink()
                    # This fails before a queue or a libuv poll handle exists.
                    revision.write_text('raise ValueError("invalid provider")\n')
                    failed = manage("attach", ok=False)
                    assert '"attached":false' in failed and "startup failed" in failed, failed
                    check()
                    revision.write_text('revision = "new"\n')
                    (root / "emit").write_text("/status")
                    manage("attach")
                    deadline = time.monotonic() + 5
                    while "reply first new" not in trace.read_text() and time.monotonic() < deadline:
                        time.sleep(.02)
                    assert "Usage" in (root / "reply").read_text()
                    assert len(requests) == 20
                    assert "private-target" not in json.dumps(requests)
                    assert all(req["tools"] == requests[0]["tools"] for req in requests)
                    return

            def preference():
                with sqlite3.connect(root / "pal.sqlite3") as conn:
                    return conn.execute("SELECT enabled, attached, config_blob FROM plugin_bundles "
                                        "WHERE plugin_id='fixture-provider'").fetchone()

            enabled, attached, config = preference()
            assert (enabled, attached) == (0, 0)
            assert json.loads(config)["legacy_channel"]
            with sqlite3.connect(root / "pal.sqlite3") as conn:
                # A previous process's attached bit cannot authorize a cold start.
                conn.execute("""UPDATE plugin_bundles SET attached=1, config_blob='{"private":1}'
                                WHERE plugin_id='fixture-provider'""")
            revision.write_text('raise ValueError("invalid provider")\n')
            with installed_services(root, url, restart=True):
                check()
                for operation in ("attach", "reload"):
                    assert "disabled" in manage(operation, ok=False)
                assert "startup failed" in manage("enable", ok=False)
                assert preference()[0] == 0
                check()
                revision.write_text('revision = "enabled"\n')
                with sqlite3.connect(root / "pal.sqlite3") as conn:
                    conn.execute("""CREATE TRIGGER refuse BEFORE UPDATE ON plugin_bundles
                                    WHEN NEW.enabled=1 BEGIN SELECT RAISE(IGNORE); END""")
                rejected = manage("enable", ok=False)
                assert "preference write failed" in rejected and '"attached":true' in rejected, rejected
                assert preference()[0] == 0
                check(("start", "enabled"))
                with sqlite3.connect(root / "pal.sqlite3") as conn:
                    conn.execute("DROP TRIGGER refuse")
                assert '"enabled":true' in manage("enable")
                check()
                assert preference() == (1, 1, '{"private":1}')
            check(("stop", "enabled"))
            with installed_services(root, url, restart=True):
                check(("start", "enabled"))
                assert '"attached":false' in manage("detach")
                check(("stop", "enabled"))
                assert preference()[0] == 1
    finally:
        server.shutdown()
        server.server_close()


def test_provider_reload_replaces_echo_rendering_in_place(tmp_path):
    root = tmp_path
    folder = root / "channel/providers/fixture-provider"
    requests = []

    def configure(root, conn):
        _providers(root, conn)
        (root / "emit").write_text("Check the plan")
        source = folder / "native_physical.py"
        source.write_text(source.read_text().replace("class Provider:", '''
from pal.channel.tool_echo import BaseToolRenderer
from pal.shared.agent_io import ChannelMessage

class Display(BaseToolRenderer):
    def render_tool(self, echo):
        if echo.tool_name == "read_checklist":
            return ChannelMessage(text=revision + " plan")
        return super().render_tool(echo)

class Provider:
    async def render_tool_echo(self, handle, frame):
        assert handle.endpoint_id == "first" and handle.reply_target == {"peer":"private-target"}
        message = Display().render(frame)
        if message:
            with (self.root / "display").open("a") as log:
                print(message.text, file=log)
'''))

    def respond(req):
        n = len(requests)
        requests.append(req)
        if n in (0, 4):
            return _tool_calls_reply(f"op{n}", [(f"call{n}", "call_tool", {
                "alias": "read_checklist", "arguments": {},
            })])
        if n == 2:
            return _tool_calls_reply("reload", [
                ("reload-provider", "call_tool", {
                    "alias": "manage_plugin", "arguments": {"name": "fixture-provider", "operation": "reload"},
                }),
                ("discover", "search_tools", {"query": "checklist"}),
            ])
        return _text_reply(f"done{n}", "Checked.")

    def verify(revision, expected):
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if ((root / "display").exists() and (root / "display").read_text().splitlines() == expected
                    and f"reply first {revision}" in (root / "trace").read_text()):
                return
            time.sleep(.01)
        pytest.fail((root / "trace").read_text())

    server, url = _start_model_server(respond)
    try:
        with installed_services(root, url, "checklist", management=True, channel_fixture=configure) as proc:
            verify("old", ["old plan"])
            # A message emitted during reload joins the socket turn and its
            # echoes go to the socket. Open a new provider turn after reload.
            (root / "emit").rename(root / "deferred")
            (folder / "revision.py").write_text('revision = "updated"\n')
            _send_socket_turn(root / "pal.sock", "Reload the provider", "reload")
            assert '"logical_unload_committed":true' in _message_texts(requests[3])
            discovered = next(m for m in requests[3]["messages"] if m.get("tool_call_id") == "discover")
            assert "read_checklist" in _message_texts({"messages": [discovered]})
            (root / "ask").touch()
            verify("updated", ["old plan", "updated plan"])
            assert proc.poll() is None and len(requests) == 6
            assert all(req["tools"] == requests[0]["tools"] for req in requests)
            assert "private-target" not in json.dumps(requests)
    finally:
        server.shutdown()
        server.server_close()


def test_channel_cannot_retire_own_reply_and_sibling_ingress_resumes():
    requests = []

    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            return _tool_calls_reply("request", [("hold", "call_tool", {
                "alias": "manage_plugin", "arguments": {"name": "fixture-provider", "operation": "reload"},
            })])
        return _text_reply("answer", "Still connected.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            (root / "self").touch()
            with installed_services(root, url, "checklist", management=True, channel_fixture=_providers):
                def wait_for(name):
                    deadline = time.monotonic() + 5
                    trace = root / "trace"
                    while f"reply {name} old" not in trace.read_text() and time.monotonic() < deadline:
                        time.sleep(.01)
                    assert f"reply {name} old" in trace.read_text(), trace.read_text()

                wait_for("second")
                assert "Still connected." in (root / "reply").read_text()
                result = _message_texts({"messages": [next(
                    m for m in requests[1]["messages"] if m.get("tool_call_id") == "hold"
                )]})
                assert '"status":"error"' in result and '"logical_unload_committed":false' in result, result
                assert '"attached":true' in result and "busy" in result, result
                (root / "ask").touch()
                wait_for("first")
                assert "Usage" in (root / "reply").read_text()
                assert "stop" not in (root / "trace").read_text()
                assert len(requests) == 2
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("case,expected", [
    ("absent", []), ("default", ["null"]), ("plugin_disabled", []),
    ("disabled", []), ("detached", []), ("custom", ["previous-sink"]),
    ("collision", None), ("wrong_port", None), ("capacity", None), ("duplicate", None),
])
def test_installed_passive_channel_defaults(case, expected):
    def configure(root, conn):
        if case == "plugin_disabled":
            conn.execute("INSERT INTO pal_runtime_settings VALUES('plugin.enabled:null_channel','false','fixture')")
        if case == "duplicate":
            conn.execute("INSERT INTO pal_runtime_settings VALUES('plugin.enabled:null_channel','false','fixture')")
            for name, target in (("null", "/dev/null"), ("other", "/dev/other")):
                conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)", (
                    name, "null", target, 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None,
                ))
        if case == "capacity":
            for index in range(63):
                conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)", (
                    f"extra-{index}", "socket", str(root / f"extra-{index}.sock"), 1, None, None, 0, 1, 0,
                    0, 0, "{}", "{}", "created", "original", None,
                ))
        if case == "collision":
            conn.execute("UPDATE channel_endpoints SET endpoint_id='null'")
        if case in {"disabled", "detached", "custom"}:
            conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)", (
                "previous-sink" if case == "custom" else "null", "null", "/dev/null", int(case != "disabled"),
                None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", "old" if case == "detached" else None,
            ))
        before.extend(conn.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id"))

    def broken(builtin):
        path = builtin / "null_channel/plugin.toml"
        path.write_text(path.read_text().replace("channel:provider_manager", "unexpected:port"))

    before = []
    event = {}
    with tempfile.TemporaryDirectory(dir="/tmp") as directory:
        root = Path(directory)
        service = installed_services(
            root, "http://127.0.0.1:1", channel_fixture=configure, ready_event=event,
            passive_plugins=() if case == "absent" else ("null_channel",),
            package_fixture=broken if case == "wrong_port" else None,
        )
        if expected is None:
            code = {"collision": 4, "wrong_port": 5, "capacity": 3, "duplicate": 3}[case]
            with pytest.raises(AssertionError, match=rf"pal-native startup error: .*'channel_code': {code}\b"):
                with service:
                    pytest.fail("Invalid passive declaration mounted")
        else:
            with service:
                assert event["passive_channel_endpoints"] == expected
                assert event["channel_endpoints"] == ["fixture-socket", *expected]
        with sqlite3.connect(root / "pal.sqlite3") as conn:
            assert list(conn.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id")) == before


@pytest.mark.parametrize("endpoint", ["null", "custom-sink"])
def test_installed_passive_channel_management(endpoint):
    pending = []
    requests = []

    def configure(root, conn):
        if endpoint != "null":
            conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)", (
                endpoint, "null", "/dev/null", 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None,
            ))

    def respond(req):
        n = len(requests)
        requests.append(req)
        if pending:
            return _tool_calls_reply(f"op{n}", [(f"call{n}", "call_tool", {
                "alias": "manage_plugin", "arguments": {"name": "null_channel", "operation": pending.pop()},
            })])
        return _text_reply(f"done{n}", "Checked.")

    def manage(operation, attached, generation, *, ok=True):
        n = len(requests)
        pending.append(operation)
        frames = _send_socket_turn(root / "pal.sock", "Manage passive channel", f"passive-{n}")
        assert "Checked." in str(frames), frames
        result = next(m for m in requests[n+1]["messages"] if m.get("tool_call_id") == f"call{n}")
        text = _message_texts({"messages": [result]})
        assert ('"status":"ok"' if ok else '"status":"error"') in text, text
        assert f'"attached":{json.dumps(attached)}' in text, text
        assert f'"generation":{generation}' in text, text
        return text

    def preference():
        with sqlite3.connect(root / "pal.sqlite3") as conn:
            assert conn.execute("SELECT endpoint_id FROM channel_endpoints WHERE channel_kind='null'").fetchall() == (
                [] if endpoint == "null" else [(endpoint,)])
            return conn.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='plugin.enabled:null_channel'").fetchone()

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            event = {}
            with installed_services(root, url, management=True, passive_plugins=("null_channel",),
                                    channel_fixture=configure, ready_event=event):
                assert event["passive_channel_endpoints"] == [endpoint]
                manage("attach", True, 1)
                assert '"logical_unload_committed":true' in manage("reload", True, 2)
                manage("detach", False, 3)
                manage("detach", False, 3)
                manage("attach", True, 4)
                assert preference() is None
                assert '"enabled":false' in manage("disable", False, 5)
                assert preference() == ("false",)
            with installed_services(root, url, restart=True, ready_event=event):
                assert event["passive_channel_endpoints"] == []
                assert "disabled" in manage("attach", False, 1, ok=False)
                assert '"enabled":true' in manage("enable", True, 2)
                assert preference() == ("true",)
            with installed_services(root, url, restart=True, ready_event=event):
                assert event["passive_channel_endpoints"] == [endpoint]
                manage("reload", True, 2)
                with sqlite3.connect(root / "pal.sqlite3") as conn:
                    conn.execute("""CREATE TRIGGER refuse BEFORE INSERT ON pal_runtime_settings
                                    WHEN NEW.setting_key='plugin.enabled:null_channel'
                                    BEGIN SELECT RAISE(ABORT, 'private diagnostic'); END""")
                failure = manage("disable", False, 3, ok=False)
                assert "preference write failed" in failure and "private diagnostic" not in failure
                assert '"logical_unload_committed":true' in failure
                assert preference() == ("true",)
                manage("attach", True, 4)
            assert all(req["tools"] == requests[0]["tools"] for req in requests)
    finally:
        server.shutdown()
        server.server_close()


def test_installed_channel_inventory_tracks_publication_and_storage(plugin_inspector):
    root, url, invoke, requests = plugin_inspector
    with installed_services(root, url, "checklist", management=True, passive_plugins=("null_channel",)):
        def names():
            rows = json.loads(invoke("list_channel_endpoints"))["items"]
            assert all("binding_key" not in row and "reply_target" not in row for row in rows)
            return [row["name"] for row in rows]

        assert names() == ["null", "fixture-socket"]
        assert "invalid_arguments" in invoke("inspect_channel_state", name="null")
        assert "invalid_arguments" in invoke("list_channel_endpoints", limit=1)
        for args in ({}, {"name": ""}, {"name": "　"}, {"name": True}, {"name": "null", "extra": 1}):
            assert "invalid_arguments" in invoke("inspect_channel_endpoint", **args)
        assert "unknown_target" in invoke("inspect_channel_endpoint", name="absent")
        first = json.loads(invoke("inspect_channel_endpoint", name=" null "))
        assert first["health"]["delivery_mode"] == "discard" and not first["auth"]["requires_auth"]
        assert '"status":"ok"' in invoke("manage_plugin", name="null_channel", operation="detach")
        state = json.loads(invoke("inspect_channel_state"))
        assert state["endpoint_count"] == 2 and state["published_endpoint_count"] == state["attached_count"] == 1
        assert names() == ["fixture-socket"]
        assert "unknown_target" in invoke("inspect_channel_endpoint", name="null")
        assert '"status":"ok"' in invoke("manage_plugin", name="null_channel", operation="attach")
        assert names() == ["null", "fixture-socket"]
        second = json.loads(invoke("inspect_channel_endpoint", name="null"))
        assert second["endpoint_hub"]["transition_epoch"] > first["endpoint_hub"]["transition_epoch"]
        with sqlite3.connect(root / "pal.sqlite3") as db:
            db.execute("UPDATE channel_endpoints SET enabled=7 WHERE endpoint_id='fixture-socket'")
        try:
            state = json.loads(invoke("inspect_channel_state"))
            assert state["health"]["status"] == "degraded" and set(state["state_errors"]) == {"fixture-socket"}
            detail = json.loads(invoke("inspect_channel_endpoint", name="fixture-socket"))
            assert detail["health"]["healthy"] and detail["diagnostics"]["partial"]
            assert "durable_config" in detail["diagnostics"]["unavailable_sections"]
            assert not json.loads(invoke("inspect_channel_endpoint", name="null"))["diagnostics"]["partial"]
            error = invoke("list_channel_endpoints")
            assert "channel_state_read_failed" in error and "fixture-socket" in error
        finally:
            with sqlite3.connect(root / "pal.sqlite3") as db:
                db.execute("UPDATE channel_endpoints SET enabled=1 WHERE endpoint_id='fixture-socket'")
        assert names() == ["null", "fixture-socket"]
        assert all(req["tools"] == requests[0]["tools"] for req in requests)


def test_installed_channel_inventory_does_not_guess_pairing(plugin_inspector):
    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "checklist", management=True, channel_fixture=_providers):
        listing = json.loads(invoke("list_channel_endpoints"))
        assert listing["diagnostics"]["partial"]
        assert listing["diagnostics"]["unavailable_sections"] == {
            "first": "pairing_unavailable", "second": "pairing_unavailable",
        }
        assert "binding-first" not in str(listing) and "binding-second" not in str(listing)
        detail = json.loads(invoke("inspect_channel_endpoint", name="first"))
        assert "binding-first" not in str(detail)
        assert detail["diagnostics"]["partial"] and detail["endpoint_hub"]["transport_present"]
        assert all(detail[section]["inspection_status"] == "unavailable" for section in ("health", "auth", "backlog"))
        assert [row["name"] for row in listing["items"] if row["paired"] is None] == ["first", "second"]
        assert '"status":"ok"' in invoke("manage_plugin", name="fixture-provider", operation="detach")
        with sqlite3.connect(root / "pal.sqlite3") as db:
            db.execute("UPDATE channel_endpoints SET enabled=7 WHERE endpoint_id='first'")
        try:
            published = json.loads(invoke("list_channel_endpoints"))
            assert [row["name"] for row in published["items"]] == ["fixture-socket"]
            state = json.loads(invoke("inspect_channel_state"))
            assert state["endpoint_count"] == 3 and set(state["state_errors"]) == {"first"}
        finally:
            with sqlite3.connect(root / "pal.sqlite3") as db:
                db.execute("UPDATE channel_endpoints SET enabled=1 WHERE endpoint_id='first'")


def test_installed_channel_message_uses_only_mounted_destination(plugin_inspector):
    root, url, invoke, requests = plugin_inspector

    def configure(root, conn):
        _providers(root, conn)
        source = root / "channel/providers/fixture-provider/native_physical.py"
        source.write_text(source.read_text().replace(
            '("fixture_provider",), Provider)',
            """("fixture_provider",), Provider, task_notice=True,
        task_destination=lambda p: ("scope-" + p.binding.endpoint, '{"peer":"private-target"}'))"""
        ).replace('        if kind == "terminal":', '''        if kind == "task_notice":
            import json
            assert handle.reply_target == {"peer":"private-target"}
            with (self.root / "notices").open("a") as log:
                print(json.dumps([self.binding.endpoint, *frames]), file=log)
        if kind == "terminal":'''))

    with installed_services(root, url, "checklist", management=True, channel_fixture=configure):
        def send(name, message, **extra):
            return invoke("send_channel_message", name=name, message=message, **extra)

        assert "slash_command_not_allowed" in send("first", "　 /reset")
        assert "message_required" in send("first", "　 ")
        assert "channel_name_required" in send(" ", "hello")
        assert "channel_not_found" in send("unknown", "hello")
        assert "active_send_unsupported" in send("fixture-socket", "hello")
        assert "invalid_arguments" in send("first", "hello", target="other")
        assert not (root / "notices").exists()
        body = "  hello /reset\n"
        result = json.loads(send(" second ", body))
        assert result["channel_id"] == "second" and result["status"] == "accepted"
        # Acceptance queues the message. The physical receipt may still own the
        # route at the next turn. Only an explicit, pre-withdrawal busy refusal
        # permits another detach. Never resubmit the message.
        deadline = time.monotonic() + 5
        while True:
            disposition = invoke("manage_plugin", name="fixture-provider", operation="detach")
            if '"status":"ok"' in disposition:
                break
            assert '"attached":true' in disposition and '"logical_unload_committed":false' in disposition, disposition
            assert "busy" in disposition and time.monotonic() < deadline, disposition
            time.sleep(.02)
        assert "channel_not_found" in send("second", "too late")
        notices = [json.loads(line) for line in (root / "notices").read_text().splitlines()]
        assert notices == [["second", ["task_notice", "scope-second", result["message_id"], body]]]
        assert "private-target" not in json.dumps(requests)
        assert all(t["function"]["name"] != "send_channel_message" for t in requests[0]["tools"])


def test_channel_attachment_rejects_missing_files_and_target_overrides(plugin_inspector):
    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "checklist", management=True):
        tool = "send_channel_attachment"
        assert "path_required" in invoke(tool, path="　 ")
        assert "file_not_found" in invoke(tool, path=str(root / "missing"))
        assert "file_not_found" in invoke(tool, path=str(root))
        assert "invalid_arguments" in invoke(tool, path=str(root), target="other")
        assert "invalid_arguments" in invoke(tool, path=str(root), caption=1)


@pytest.mark.parametrize("physical", [False, True])
def test_channel_attachment_uses_current_turn_only(tmp_path, physical):
    import hashlib

    requests = []
    file = tmp_path / "note.txt"
    file.write_bytes(b"private fixture\n" * 9001)
    root = tmp_path / "r"
    root.mkdir(mode=0o700)

    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            return _tool_calls_reply("request", [("send", "call_tool", {
                "name": "send_channel_attachment",
                "args": {"path": str(file), "file_name": "reply.txt", "caption": "  here  "},
            })])
        return _text_reply("answer", "Delivered locally.")

    def configure(root, conn):
        _providers(root, conn)
        source = root / "channel/providers/fixture-provider/native_physical.py"
        source.write_text(source.read_text().replace(
            '("fixture_provider",), Provider)',
            '("fixture_provider",), Provider, task_notice=True, task_attachment=True)'
        ).replace('        if kind == "terminal":', '''        if kind == "task_attachment":
            import json
            assert handle.reply_target == {"peer":"private-target"}
            with (self.root / "files").open("a") as log:
                print(json.dumps([self.binding.endpoint, *frames]), file=log)
        if kind == "terminal":'''))

    if physical:
        (root / "emit").write_text("Send a file")
    server, url = _start_model_server(respond)
    try:
        with installed_services(root, url, "checklist", management=True, channel_fixture=configure):
            if physical:
                deadline = time.monotonic() + 10
                while not (root / "reply").exists() and time.monotonic() < deadline:
                    time.sleep(.01)
                assert "Delivered locally." in (root / "reply").read_text()
            else:
                frames = _send_socket_turn(root / "pal.sock", "Send a file", "from-socket")
                assert "Delivered locally." in str(frames), frames
            result = _message_texts({"messages": [
                msg for msg in requests[1]["messages"] if msg.get("tool_call_id") == "send"
            ]})
            assert result == "Queued attachment for delivery: reply.txt."
            assert "private-target" not in json.dumps(requests)
            if physical:
                row, = (root / "files").read_text().splitlines()
                name, frame = json.loads(row)
                assert name == "first" and frame[0] == "task_attachment" and frame[1]
                from uuid import UUID
                assert UUID(frame[2]).version == 4
                assert frame[3:] == [str(file.resolve()), "reply.txt", "text/plain", "  here  ", hashlib.sha256(file.read_bytes()).hexdigest()]
            else:
                assert not (root / "files").exists()
                item, = [frame for frame in frames if frame["type"] == "attachment"]
                assert item["request_id"] == "from-socket"
                assert item["file_name"] == "reply.txt" and item["path"] == str(file.resolve())
                assert item["caption"] == "  here  " and item["mime_type"] == "text/plain"
    finally:
        server.shutdown()
        server.server_close()


def test_native_single_endpoint_lifecycle(plugin_inspector):
    root, url, invoke, requests = plugin_inspector
    trace = root / "trace"

    def change(operation, name="first"):
        return invoke("manage_channel_endpoint", name=name, operation=operation)

    def check(*events):
        assert trace.read_text().splitlines() == list(events)
        trace.write_text("")

    def stored():
        with sqlite3.connect(root / "pal.sqlite3") as conn:
            return conn.execute("SELECT enabled, detached_at IS NULL, binding_key FROM channel_endpoints "
                                "WHERE endpoint_id='first'").fetchone()

    with installed_services(root, url, "checklist", management=True, channel_fixture=_providers):
        assert sorted(trace.read_text().splitlines()) == ["start first old", "start second old"]
        trace.write_text("")
        assert "channel_not_found" in change("attach", "fixture-provider")
        assert "invalid_arguments" in change("reload")
        for op in ("disable", "detach"):
            assert "recovery_socket_control_channel" in change(op, "fixture-socket")
        assert json.loads(change("attach"))["changed"] is False
        check()
        (root / "channel/providers/fixture-provider/revision.py").write_text('revision = "next"\n')
        assert json.loads(change("restart"))["changed"]
        check("stop first old", "start first old")
        assert not json.loads(change("disable"))["enabled"]
        assert stored() == (0, 1, "binding-first")
        assert not json.loads(invoke("inspect_channel_endpoint", name="first"))["enabled"]
        assert "channel_disabled" in invoke("send_channel_message", name="first", message="refuse")
        assert json.loads(change("enable"))["enabled"]
        assert stored() == (1, 1, "binding-first")
        check()
        with sqlite3.connect(root / "pal.sqlite3") as conn:
            conn.execute("""CREATE TRIGGER refuse BEFORE UPDATE OF enabled ON channel_endpoints
                            WHEN NEW.enabled=0 BEGIN SELECT RAISE(IGNORE); END""")
        assert "channel_state_write_failed" in change("disable")
        assert json.loads(invoke("inspect_channel_endpoint", name="first"))["enabled"]
        assert stored() == (1, 1, "binding-first")
        with sqlite3.connect(root / "pal.sqlite3") as conn:
            conn.execute("DROP TRIGGER refuse")
        assert not json.loads(change("detach"))["attached"]
        assert stored() == (1, 0, "binding-first")
        check("stop first old")
        assert "channel_transition_failed" in change("restart")
        assert "first" not in [item["name"] for item in json.loads(invoke("list_channel_endpoints"))["items"]]
        assert json.loads(invoke("inspect_channel_endpoint", name="second"))["attached"]
        assert '"status":"ok"' in invoke("manage_plugin", name="fixture-provider", operation="reload")
        check("stop second old", "start second next")
        assert json.loads(change("attach"))["attached"]
        assert stored() == (1, 1, "binding-first")
        check("start first next")
        assert not json.loads(change("detach"))["attached"]
        check("stop first next")
    check("stop second next")
    with installed_services(root, url, restart=True):
        check("start second next")
        assert json.loads(change("attach"))["attached"]
        check("start first next")
        assert not json.loads(change("disable"))["enabled"]
    trace.write_text("")
    with installed_services(root, url, restart=True):
        check("start second next")
        assert json.loads(change("enable"))["enabled"]
        check("start first next")
        assert stored() == (1, 1, "binding-first")
    assert "private-target" not in json.dumps(requests)


@pytest.mark.parametrize("name", ["null", "other-sink"])
def test_native_discard_endpoint_preferences(plugin_inspector, name):
    root, url, invoke, _ = plugin_inspector

    def configure(root, conn):
        if name != "null":
            conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                         (name, "null", "/dev/null", 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None))

    def change(operation):
        result = json.loads(invoke("manage_channel_endpoint", name=name, operation=operation))
        assert result["endpoint_id"] == name and "error_code" not in result, result
        return result

    def published():
        return name in [item["name"] for item in json.loads(invoke("list_channel_endpoints"))["items"]]

    with installed_services(root, url, management=True, passive_plugins=("null_channel",), channel_fixture=configure):
        assert not change("attach")["changed"]
        assert change("restart")["attached"]
        assert not change("disable")["enabled"]
        assert published()
        assert "channel_disabled" in invoke("send_channel_message", name=name, message="offline")
    with installed_services(root, url, restart=True):
        assert not published()
        assert change("enable")["enabled"]
        assert published()
        assert not change("detach")["attached"]
        assert not published()
        assert '"status":"ok"' in invoke("manage_plugin", name="null_channel", operation="reload")
        assert not published()
    with installed_services(root, url, restart=True):
        assert not published()
        assert change("attach")["attached"]
        assert published()
        assert '"status":"accepted"' in invoke("send_channel_message", name=name, message="offline")
        with sqlite3.connect(root / "pal.sqlite3") as conn:
            assert conn.execute("SELECT endpoint_id,enabled,detached_at,binding_key FROM channel_endpoints "
                                "WHERE channel_kind='null'").fetchall() == [(name, 1, None, "/dev/null")]


def test_channel_reactivation_reads_committed_preferences(plugin_inspector):
    root, url, invoke, _ = plugin_inspector

    def configure(root, conn):
        _providers(root, conn)
        source = root / "channel/providers/fixture-provider/native_physical.py"
        source.write_text(source.read_text().replace("        self.binding = binding", """        from pal.channel.native_endpoint_record import read_physical_endpoint
        read_physical_endpoint(binding)
        self.binding = binding"""))

    def change(name, operation):
        return invoke("manage_channel_endpoint", name=name, operation=operation)

    with installed_services(root, url, "checklist", management=True, channel_fixture=configure):
        assert not json.loads(change("first", "disable"))["enabled"]
        assert not json.loads(change("second", "detach"))["attached"]
    with installed_services(root, url, restart=True):
        assert json.loads(change("first", "enable"))["enabled"]
        (root / "reject").touch()
        assert "channel_transition_failed" in change("second", "attach")
        with sqlite3.connect(root / "pal.sqlite3") as conn:
            assert conn.execute("SELECT detached_at IS NOT NULL FROM channel_endpoints WHERE endpoint_id='second'").fetchone() == (1,)
        (root / "reject").unlink()
        result = change("second", "attach")
        assert json.loads(result)["attached"], result


def test_native_auxiliary_socket_control_preserves_recovery(plugin_inspector):
    import socket

    from pal.channel.endpoints.socket_protocol import pack_socket_message

    root, url, invoke, requests = plugin_inspector
    auxiliary = root / "aux.sock"

    def configure(root, conn):
        conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                     ("aux", "socket", str(auxiliary), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None))

    def change(operation, name="aux"):
        result = invoke("manage_channel_endpoint", name=name, operation=operation)
        body, _, metadata = result.partition("\n\nTool result metadata: ")
        record, end = json.JSONDecoder().raw_decode(body)
        if "error_code" in record:
            # Failure guidance follows the JSON body. Inspect the actual effect
            # separately so a submitted operation cannot look like a refusal.
            assert body[end:].strip() and "did not start" in body[end:]
        else:
            assert not body[end:].strip()
        return record

    def stored():
        with sqlite3.connect(root / "pal.sqlite3") as conn:
            return conn.execute("SELECT enabled, detached_at IS NULL FROM channel_endpoints WHERE endpoint_id='aux'").fetchone()

    def check_both():
        for path in (root / "pal.sock", auxiliary):
            frames = _send_socket_turn(path, "test connection", "private-" + path.stem)
            assert "Checked." in str(frames), frames

    with installed_services(root, url, "checklist", management=True, channel_fixture=configure):
        check_both()
        for op in ("detach", "disable"):
            assert change(op, "fixture-socket")["reason"] == "recovery_socket_control_channel"
        assert not change("attach")["changed"]
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as held:
            held.settimeout(3)
            held.connect(str(auxiliary))
            held.sendall(pack_socket_message({"type": "user_message", "text": "hold a peer",
                                              "request_id": "held", "attachments": []}))
            assert held.recv(1)
            refused = change("restart")
            assert refused["error_code"] == "channel_transition_failed" and "busy" in refused["diagnostic"]
            assert stored() == (1, 1)
        check_both()
        assert change("restart")["changed"]
        check_both()
        assert not change("disable")["enabled"]
        assert stored() == (0, 1)
        assert not json.loads(invoke("inspect_channel_endpoint", name="aux"))["enabled"]
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
            peer.settimeout(3)
            peer.connect(str(auxiliary))
            try:
                peer.sendall(pack_socket_message({"type": "user_message", "text": "never-replay-this",
                                                  "request_id": "while-disabled", "attachments": []}))
                assert peer.recv(1) == b""
            except (BrokenPipeError, ConnectionResetError):
                pass
        assert change("enable")["enabled"]
        check_both()
        assert "never-replay-this" not in json.dumps(requests)
        assert not change("detach")["attached"]
        assert not auxiliary.exists() and stored() == (1, 0)
    with installed_services(root, url, restart=True):
        assert not auxiliary.exists()
        assert change("attach")["attached"]
        assert stored() == (1, 1)
        check_both()
        assert not change("disable")["enabled"]
    with installed_services(root, url, restart=True):
        assert not auxiliary.exists()
        assert change("enable")["enabled"]
        check_both()


def test_native_channel_auth_rotation(plugin_inspector):
    root, url, invoke, _ = plugin_inspector

    def configure(root, conn):
        _providers(root, conn)
        source = root / "channel/providers/fixture-provider/native_physical.py"
        source.write_text(source.read_text().replace('("fixture_provider",), Provider)',
                                                     '("fixture_provider",), Provider, auth_fields=("token",))').replace(
            '        self.trace("start")', '''        from pal.channel.native_endpoint_record import read_physical_endpoint
        token = read_physical_endpoint(self.binding).binding_metadata.get("token")
        if token == "offline-bad":
            raise ValueError("fixture refused")
        self.trace("rotated" if token == "offline-new" else "start")'''))

    def rotate(name, **material):
        result = invoke("set_channel_endpoint_auth_material", name=name, material=material)
        assert "offline-" not in result
        return result

    def record(name):
        with sqlite3.connect(root / "pal.sqlite3") as conn:
            return json.loads(conn.execute("SELECT binding_metadata FROM channel_endpoints WHERE endpoint_id=?", (name,)).fetchone()[0])

    with installed_services(root, url, "checklist", management=True, passive_plugins=("null_channel",), channel_fixture=configure):
        assert "unknown_target" in rotate("missing", token="offline-private")
        assert "invalid_material" in rotate("first", token=" ")
        assert "invalid_material" in rotate("first", token="offline-new", extra="offline-other")
        assert "accepted_keys" in rotate("null", token="offline-private")
        assert record("null") == {"auth_keys": ["token"], "paired": True}
        assert "accepted_keys" in rotate("first", token="  offline-new ")
        assert record("first") == {"auth_keys": ["token"], "token": "offline-new"}
        assert "accepted_keys" in rotate("first", token="offline-new")
        assert (root / "trace").read_text().count("rotated first") == 1
        assert "channel_auth_activation_failed" in rotate("first", token="offline-bad")
        assert record("first")["token"] == "offline-new"
        trace = (root / "trace").read_text()
        assert trace.count("rotated first") == 2 and "stop second" not in trace
        assert record("second") == {}
        with sqlite3.connect(root / "pal.sqlite3") as conn:
            conn.execute("CREATE TRIGGER no_auth BEFORE UPDATE OF binding_metadata ON channel_endpoints BEGIN SELECT RAISE(IGNORE); END")
        assert "channel_auth_write_failed" in rotate("first", token="offline-other")
        assert record("first")["token"] == "offline-new" and (root / "trace").read_text() == trace
        with sqlite3.connect(root / "pal.sqlite3") as conn:
            conn.execute("DROP TRIGGER no_auth")
            conn.execute("""CREATE TRIGGER refuse_undo BEFORE UPDATE OF binding_metadata ON channel_endpoints
                            WHEN old.endpoint_id='first' AND json_extract(old.binding_metadata, '$.token')='offline-bad'
                            BEGIN SELECT RAISE(IGNORE); END""")
        result = rotate("first", token="offline-bad")
        assert "channel_auth_unconfirmed" in result and "reconcile_first" in result
        assert record("first")["token"] == "offline-bad"
        assert "stop second" not in (root / "trace").read_text()


@pytest.mark.parametrize("repair", [False, True], ids=["cold", "repair"])
def test_channel_and_tools_share_one_physical_attachment(plugin_inspector, repair):
    """Two endpoints, one process, one management action and attachment-bound custody."""
    import os
    import subprocess

    from tests.native_service_fixture import ServiceDiagnostics

    root, url, invoke, requests = plugin_inspector
    start = root / "start-channel"
    log = ServiceDiagnostics()

    def composite(root, db):
        prefix = Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"])
        _providers(root, db)
        folder = root / "channel/providers/fixture-provider"
        script = folder / "channel_host.py"
        script.write_text('''from pathlib import Path
import os
from pal.channel.sidecar import Channel
from pal.plugins.sidecar import Result

app = Channel("fixture-provider", Path(__file__).parent)
@app.tool(alias="channel_pid", canonical="fixture.channel_pid", domain="fixture", module_id="fixture",
          description="Read the physical channel process id.", use_when="Check the channel.",
          do_not_use_when="Changing state.", is_parallel_safe=False,
          input_schema={"type":"object","properties":{},"additionalProperties":False})
async def pid(args):
    return Result("device-" + str(os.getpid()), "none")

app.run()
''')
        contract = subprocess.check_output(
            [prefix / "bin/python", "-B", script, "--describe"], cwd=folder,
            env={"PYTHONPATH": str(prefix / "lib/pal-native"), "PAL_PLUGIN_STATE": str(root)}, timeout=15)
        (folder / "sidecar.json").write_bytes(contract)
        entry = folder / "native_physical.py"
        entry.write_text(entry.read_text().replace(
            'self.trace("start")',
            '''self.trace("start")
        (self.root / "starting").touch()
        limit = asyncio.get_running_loop().time() + 8
        while not (self.root / "start-channel").exists() and asyncio.get_running_loop().time() < limit:
            await asyncio.sleep(.02)
        (self.root / self.binding.endpoint).write_text("device-" + str(__import__("os").getpid()))'''))

        if repair:
            (folder / "provider.toml").rename(root / "saved-provider")
            (folder / "provider.toml").write_text("[")

    plan = {"protocol": "pal.sidecar.v1", "providers": {"checklist": {}}, "management": True,
            "channels": {"fixture-provider": {"tools": True}}}
    with installed_services(root, url, "checklist", management=True, channel_fixture=composite, host_plan=plan,
                            wait_devices=False, live_diagnostics=log) as resident:
        if repair:
            assert "invalid_route" in invoke("channel_pid")
            assert not (root / "starting").exists()
            (root / "saved-provider").replace(root / "channel/providers/fixture-provider/provider.toml")
            start.touch()
            response = invoke("manage_plugin", name="@channel/providers/fixture-provider", operation="reload")
            assert '"status":"ok"' in response, response
        else:
            try:
                limit = time.monotonic() + 6
                while not (root / "starting").exists():
                    assert time.monotonic() < limit
                    time.sleep(.02)
                assert '"attached":false' in invoke("inspect_plugin", name="fixture-provider")
                assert "invalid_route" in invoke("channel_pid")
                assert not (root / "first").exists()
            finally:
                start.touch()
            deadline = time.monotonic() + 6
            log.wait("plugin fixture-provider initial registered", deadline=deadline)
        deadline = time.monotonic() + 6
        while not all((root / name).exists() for name in ("first", "second")):
            assert time.monotonic() < deadline
            time.sleep(.01)

        def device():
            value = (root / "first").read_text()
            assert (root / "second").read_text() == value
            assert invoke("channel_pid") == value
            return value

        def manage(action):
            response = invoke("manage_plugin", name="fixture-provider", operation=action)
            assert '"status":"ok"' in response, response
            assert resident.poll() is None

        first = device()
        manage("reload")
        second = device()
        assert first != second
        manage("detach")
        missing = invoke("channel_pid")
        assert "device-" not in missing and "provider_unavailable" not in missing, missing
        manage("attach")
        assert device() != second
        assert all(row["tools"] == requests[0]["tools"] for row in requests)


@pytest.mark.parametrize("filename,body", [
    ("provider.toml", "["),
    ("sidecar.json", "["),
    ("channel_host.py", "raise SystemExit(43)\n"),
    # The Hub must reap a child that drops Portal but remains alive.
    ("channel_host.py", "import os, time\nos.close(3)\ntime.sleep(10)\n"),
], ids=["manifest", "contract", "exit", "disconnect"])
def test_broken_channel_does_not_take_socket_or_other_plugins_down(plugin_inspector, filename, body):
    root, url, invoke, _ = plugin_inspector

    path = root / "channel/providers/fixture-provider" / filename
    original = []

    def broken(runtime, conn):
        _providers(runtime, conn)
        original.append(path.read_bytes())
        path.write_text(body)

    with installed_services(root, url, "checklist", management=True, channel_fixture=broken):
        assert _send_socket_turn(root / "pal.sock", "/status", "health")[-1]["type"] == "done"
        assert json.loads(invoke("inspect_plugin", name="checklist"))["available"]
        devices = json.loads(invoke("list_plugins"))["items"]
        target = "@channel/providers/fixture-provider" if filename == "provider.toml" else "fixture-provider"
        item, = [row for row in devices if row["name"] == target]
        assert item["present"] and not item["available"] and not item["attached"], item
        if filename == "provider.toml":
            for operation in ("attach", "disable", "reload"):
                assert '"status":"ok"' not in invoke("manage_plugin", name=target, operation=operation)
            for wrong in (original[0].replace(b"fixture-provider", b"another"), original[0].replace(b"enabled=true", b"enabled=false")):
                assert wrong != original[0]
                path.write_bytes(wrong)
                assert '"status":"ok"' not in invoke("manage_plugin", name=target, operation="reload")
            assert not (root / "trace").exists()
        else:
            assert item["load_error"]
        path.write_bytes(original[0])
        if filename == "provider.toml":
            invoke("rescan_plugins")
        repaired = invoke("manage_plugin", name=target, operation="reload")
        assert '"status":"ok"' in repaired, repaired
        actual = json.loads(invoke("inspect_plugin", name="fixture-provider"))
        assert actual["available"] and actual["attached"] and "disk_error" not in actual, actual
        if filename == "provider.toml":
            assert '"status":"ok"' not in invoke("manage_plugin", name=target, operation="reload")
            assert (root / "trace").read_text().splitlines() == ["start first old", "start second old"]
            assert _send_socket_turn(root / "pal.sock", "/status", "repaired")[-1]["type"] == "done"
            path.write_text("[")
            invoke("rescan_plugins")
            damaged = json.loads(invoke("inspect_plugin", name="fixture-provider"))
            assert damaged["available"] and damaged["disk_error"], damaged
            path.write_bytes(original[0])


def test_channel_start_failure_keeps_working_endpoint_visible(plugin_inspector):
    root, url, invoke, _ = plugin_inspector

    def partial(runtime, conn):
        _providers(runtime, conn)
        (runtime / "reject").touch()  # Only the second endpoint refuses startup.
        (runtime / "emit").write_text("/status")

    with installed_services(root, url, "checklist", management=True, channel_fixture=partial):
        deadline = time.monotonic() + 5
        while "reply first old" not in (root / "trace").read_text() and time.monotonic() < deadline:
            time.sleep(.02)
        assert "Usage" in (root / "reply").read_text()
        info = json.loads(invoke("inspect_plugin", name="fixture-provider"))
        assert info["attached"] and info["available"] and info["load_error"], info
