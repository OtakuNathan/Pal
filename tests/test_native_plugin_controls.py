"""Human-only plugin controls through the installed native resident."""
import json
from pathlib import Path
import socket
import tempfile
import time

import pytest

from tests.isolated_demo.developer.test_native_active_tools import (
    _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync
from tests.native_service_fixture import installed_services
from tests.test_native_channel_management import _providers
from tests.test_native_plugin_management import _install_dependency_fixture


def _channels(root, conn):
    _providers(root, conn)
    module = root / "channel/providers/fixture-provider/native_physical.py"
    source = module.read_text().replace(
        'self.trace("start")', 'self.trace("start")\n        await menu(self, self.binding.command_menu)'
    )
    source = source.replace('def native_registration():', """
import json

class PanelProvider(Provider):
    async def start(self):
        await super().start()
        if self.binding.endpoint == "first" and (self.root / "defer-panel").exists():
            self.panel_task = asyncio.create_task(self.after_reload())

    async def after_reload(self):
        # A /control sent during the management turn gets the immediate,
        # read-only catalogue. Exercise the interactive card after settlement.
        while not (self.root / "emit").exists():
            await asyncio.sleep(.01)
        self.ask((self.root / "emit").read_text())

    async def stop(self):
        if hasattr(self, "panel_task"):
            self.panel_task.cancel()
            await asyncio.gather(self.panel_task, return_exceptions=True)
        await super().stop()

    async def render(self, handle, frames, kind):
        if kind == "terminal":
            for frame in frames:
                if frame[0] == "text" and "/confirm plugin-" in frame[1]:
                    assert not (self.root / "actions").exists()
                    token = frame[1].splitlines()[-1]
                    envelope = ChannelEnvelope(
                        event=EventEnvelope(event_kind=EventKind.USER_MESSAGE, source_kind=SourceKind.CHANNEL,
                                            payload={"text": token}, correlation_id="panel-approval"),
                        endpoint=EndpointConfig("first", "fixture_provider", "binding-first"),
                        response_handle=handle)
                    self.trace("offered")
                    actor = "foreign" if (self.root / "foreign").exists() else "actor"
                    assert self.offer(envelope, actor, token)
                    return
                if frame[0] == "interaction":
                    card = json.loads(frame[2])
                    assert card["interaction_kind"] == "control_panel"
                    button = next(b for row in card["buttons"] for b in row if b["label"] == "Demo")
                    envelope = ChannelEnvelope(
                        event=EventEnvelope(event_kind=EventKind.INTERACTION_RESULT, source_kind=SourceKind.CHANNEL,
                                            payload={}, correlation_id="panel-selection"),
                        endpoint=EndpointConfig("first", "fixture_provider", "binding-first"),
                        response_handle=handle)
                    assert self.offer(envelope, "actor", ("control_panel", card["interaction_id"], button["token"], None))
                    return
        await super().render(handle, frames, kind)

async def menu(provider, entries):
    with (provider.root / (provider.binding.endpoint + ".menu")).open("a") as log:
        print(",".join(row[0] for row in entries), file=log)

def native_registration():""")
    module.write_text(source.replace('("fixture_provider",), Provider)', '("fixture_provider",), PanelProvider, interactive=True, control_panel=True, menu_update=menu)'))


def _fixture(folder):
    _install_dependency_fixture(folder, (("demo", []), ("peer", [])))
    folder = folder / "demo"
    manifest = folder / "plugin.toml"
    manifest.write_text(manifest.read_text().replace("requires_ports = []", 'requires_ports = ["core:control"]'))
    module = folder / "native_tools.py"
    module.write_text('''import sys
from pal.execution.native_tool_facet import FacetToolSession

PAL_TOOL_FACET_API = 3

def register_native_tools(add, root, policy):
    from pal.control.contracts import ControlCommandSpec, ControlAction, ControlInteractionSpec
    from pal.core.control_action_registry import ControlActionSpec
    from pal.execution.tool_facade import LifecycleAccess
    from pal.plugins.native_controls import reply
    assert "pal.control.service" not in sys.modules
    from pathlib import Path
    if "--describe" not in sys.argv:
        root = Path(__file__).resolve().parents[4]
    revision = (root / "revision").read_text()

    def parse(invocation):
        assert invocation.route is None and invocation.command_name == "demo"
        if invocation.source_kind == "interaction":
            assert not invocation.raw_text and not invocation.argv
            return ControlAction("demo_ping", "demo", args={"words": ["panel"]})
        assert invocation.source_kind == "channel" and invocation.raw_text.startswith("/")
        if invocation.argv == ("confirm",):
            with (root / "parses").open("a") as log:
                print("parsed", file=log)
            return ControlAction("demo_ping", "demo", args={"words": [(root / "payload").read_text()]},
                                 requires_user_confirmation=True)
        return ControlAction("demo_ping", "other" if invocation.argv == ("wrong",) else "demo",
                             args={"words": invocation.argv})

    def interact(choice):
        assert choice.action_key == "demo.open" and choice.interaction_kind == "control_panel"
        assert choice.interaction_id and not choice.action_args
        assert choice.route is None and not choice.trusted_actor
        return ControlAction("demo_ping", "demo", args={"words": ["custom"]})

    async def run(action):
        assert action.route is None
        words = action.args["words"]
        with (root / "actions").open("a") as log:
            print("|".join(words), file=log)
        if words == ["model-output"]:
            (root / "model-triggered-control").touch()
        if words == ["fail"]:
            raise RuntimeError("private diagnostic")
        await reply(action, revision + " " + "|".join(words))

    custom = (root / "custom").exists()
    key = "control.reset.confirm" if revision == "reserved" else "demo.open"
    return FacetToolSession(
        control_commands=(ControlCommandSpec("demo", parse, aliases=(revision,),
                         description=("界" * 257 if revision == "oversize" else "Private demo command"), show_in_panel=True,
                         confirm_policy="confirm" if (root / "confirm-policy").exists() else "none",
                         panel_button=True, panel_label="Demo",
                         interaction_action_key=key if custom else "control.command.run"),),
        control_interactions=(ControlInteractionSpec(key, interact),) if custom and revision != "missing" else (),
        control_action_handlers={"demo_ping": ControlActionSpec(run, lifecycle_access=LifecycleAccess.EXCLUSIVE)},
    )
''')


@pytest.mark.parametrize("custom", [False, True])
def test_installed_human_plugin_controls(custom):
    requests = []
    pending = []

    def respond(request):
        n = len(requests)
        requests.append(request)
        if pending:
            return _tool_calls_reply(f"op{n}", [(f"call{n}", "call_tool", {
                "alias": "manage_plugin", "arguments": pending.pop(),
            })])
        return _text_reply(f"done{n}", "/demo model-output")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            from tests.native_service_fixture import render_probe
            revision = root / "revision"
            def revise(value):
                revision.write_text(value)
                render_probe(root, "demo")
            revision.write_text("old")
            if custom:
                (root / "custom").touch()
            (root / "defer-panel").touch()
            with installed_services(root, url, "demo", "peer", package_fixture=_fixture, channel_fixture=_channels, management=True):
                index = 0

                def send(line):
                    nonlocal index
                    index += 1
                    return _send_socket_turn(root / "pal.sock", line, f"control-{index}")

                def expect(line, text):
                    n = len(requests)
                    frames = send(line)
                    assert text in "".join(frame.get("text") or "" for frame in frames), frames
                    assert len(requests) == n

                def manage(operation, name="demo", ok=True):
                    n = len(requests)
                    pending.append({"name": name, "operation": operation})
                    send("Manage the plugin")
                    assert len(requests) == n + 2
                    result = next(m for m in requests[-1]["messages"] if m.get("tool_call_id") == f"call{n}")
                    assert ('"status":"ok"' if ok else '"status":"error"') in str(result["content"]), result

                def menus(enabled, *, minimum=1):
                    for endpoint in ("first", "second"):
                        path = root / f"{endpoint}.menu"
                        until = time.monotonic() + 4
                        while time.monotonic() < until:
                            lines = path.read_text().splitlines() if path.exists() else []
                            if len(lines) >= minimum and ("demo" in lines[-1].split(",")) == enabled:
                                break
                            time.sleep(.02)
                        else:
                            raise AssertionError((endpoint, lines))

                def expect_panel(version):
                    until = time.monotonic() + 5
                    while time.monotonic() < until:
                        if (root / "trace").read_text().splitlines().count("reply first old") >= (1 if version == "old" else 2):
                            break
                        time.sleep(.02)
                    assert (root / "reply").read_text() == version + (" custom" if custom else " panel")
                    (root / "emit").unlink()

                menus(True)
                (root / "emit").write_text("/control")
                expect_panel("old")
                expect("/control", "Private demo command")
                expect("/OLD@Pal one 'two words'", "old one|two words")
                for reason in ("wrong", "fail"):
                    frames = send("/demo " + reason)
                    assert frames[-1]["type"] == "error" and "private diagnostic" not in str(frames), frames
                assert not requests
                manage("reload", "peer")
                expect("/demo after", "old after")
                manage("detach")
                menus(False)
                assert "Private demo command" not in str(send("/control"))
                revise("oversize")
                manage("attach", ok=False)
                menus(False)
                assert "/demo" not in str(send("/control"))
                assert sorted((root / "trace").read_text().splitlines()) == ["reply first old", "start first old", "start second old"]
                manage("reload", "fixture-provider")
                menus(False, minimum=3)
                revise("status")
                manage("attach", ok=False)
                expect("/status", '"event":"status"')
                if custom:
                    for invalid in ("reserved", "missing"):
                        revise(invalid)
                        manage("attach", ok=False)
                        assert "/demo" not in str(send("/control"))
                revise("new")
                manage("attach")
                menus(True)
                expect("/new changed", "new changed")
                assert "new changed" not in str(send("/old changed"))
                assert all(req["tools"] == requests[0]["tools"] for req in requests)
                assert "Private demo command" not in json.dumps(requests)
                assert "two words" not in json.dumps(requests)
                assert "demo.open" not in json.dumps(requests)
                (root / "defer-panel").touch()
                manage("reload", "fixture-provider")
                menus(True, minimum=5)
                (root / "emit").write_text("/control")
                expect_panel("new")
                expect("/new live", "new live")
                assert not (root / "model-triggered-control").exists()
    finally:
        server.shutdown()
        server.server_close()


def test_reply_authority_expires_with_callback():
    import asyncio
    from pal.control.contracts import ControlAction
    from pal.core.control_action_registry import ControlActionSpec
    from pal.plugins.native_controls import Callbacks, reply

    async def exercise():
        release = asyncio.Event()
        pending = []

        async def late(action):
            await release.wait()
            await reply(action, "stale")

        async def run(action):
            with pytest.raises(RuntimeError):
                await reply(ControlAction("demo_ping", "demo"), "foreign")
            pending.append(asyncio.create_task(late(action)))
            await reply(action, "first")
            await reply(action, "second")

        callbacks = Callbacks(1, (), (("demo_ping", ControlActionSpec(run)),))
        result = await callbacks.execute(1, dict(kind="demo_ping", scope="demo", target="", args={}, notes="", confirm=False))
        assert json.loads(result) == {"replies": ["first", "second"]}
        release.set()
        with pytest.raises(RuntimeError):
            await pending[0]

    asyncio.run(exercise())


@pytest.mark.parametrize("policy", [False, True])
def test_confirmation_retains_one_exact_action(policy):
    requests = []

    def respond(request):
        requests.append(request)
        return _text_reply("unexpected", "unexpected model call")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            (root / "revision").write_text("old")
            (root / "payload").write_text("original")
            if policy:
                (root / "confirm-policy").touch()
            with installed_services(root, url, "demo", "peer", package_fixture=_fixture, management=True):
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as connection:
                    connection.settimeout(10)
                    connection.connect(str(root / "pal.sock"))
                    with connection.makefile("rb") as stream:
                        index = 0

                        def send(text):
                            nonlocal index
                            index += 1
                            request = f"confirm-{index}"
                            connection.sendall(pack_sidecar_message({
                                "type": "user_message", "request_id": request, "text": text, "attachments": [],
                            }))
                            replies = []
                            while True:
                                frame = read_sidecar_message_sync(stream)
                                assert frame["request_id"] == request
                                replies.append(frame.get("text", ""))
                                if frame["type"] in {"done", "error", "llm_done"}:
                                    return "".join(replies)

                        def offer():
                            response = send("/demo original" if policy else "/demo confirm")
                            assert "Confirm /demo" in response, response
                            command = response.splitlines()[-1]
                            assert command.startswith("/confirm plugin-")
                            return command

                        # A foreign connection and a stale identity cannot
                        # consume or retire the current owner's one-shot draft.
                        actions = root / "actions"
                        token = offer()
                        assert not actions.exists()
                        foreign = _send_socket_turn(root / "pal.sock", token, "foreign")
                        assert foreign[-1]["type"] == "error", foreign
                        assert not actions.exists()
                        send(token + "0")
                        assert not actions.exists()
                        send("/status")
                        assert not actions.exists()
                        (root / "payload").write_text("changed")
                        assert "old original" in send(token)
                        send(token)
                        assert actions.read_text().splitlines() == ["original"]

                        # Replacing a draft revokes precisely its previous ID.
                        previous = offer()
                        current = offer()
                        assert current != previous
                        send(previous)
                        assert actions.read_text().splitlines() == ["original"]
                        expected = "original" if policy else "changed"
                        assert "old " + expected in send(current)
                        send(current)
                        assert actions.read_text().splitlines() == ["original", expected]
                        if not policy:
                            assert (root / "parses").read_text().splitlines() == ["parsed"] * 3
                        assert not requests
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("foreign", [False, True])
def test_panel_confirmation_is_bound_to_channel_actor(foreign):
    requests = []

    def respond(request):
        requests.append(request)
        return _text_reply("unexpected", "unexpected model call")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            (root / "revision").write_text("old")
            (root / "defer-panel").touch()
            (root / "custom").touch()
            (root / "confirm-policy").touch()
            if foreign:
                (root / "foreign").touch()
            with installed_services(root, url, "demo", "peer", package_fixture=_fixture, channel_fixture=_channels, management=True):
                (root / "emit").write_text("/control")
                until = time.monotonic() + 6
                while time.monotonic() < until:
                    trace = (root / "trace").read_text().splitlines()
                    if "reply first old" in trace:
                        break
                    time.sleep(.02)
                assert "offered first old" in trace and "reply first old" in trace, trace
                if foreign:
                    assert not (root / "actions").exists()
                else:
                    assert (root / "actions").read_text().splitlines() == ["custom"]
                    assert (root / "reply").read_text() == "old custom"
                assert not requests
    finally:
        server.shutdown()
        server.server_close()
