"""Human-only plugin controls through the installed native resident."""
import json
from pathlib import Path
import tempfile
import time

from tests.isolated_demo.developer.test_native_active_tools import (
    _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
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
async def menu(provider, entries):
    with (provider.root / (provider.binding.endpoint + ".menu")).open("a") as log:
        print(",".join(row[0] for row in entries), file=log)

def native_registration():""")
    module.write_text(source.replace('("fixture_provider",), Provider)', '("fixture_provider",), Provider, menu_update=menu)'))


def _fixture(folder):
    _install_dependency_fixture(folder, (("demo", []), ("peer", [])))
    folder = folder / "demo"
    manifest = folder / "plugin.toml"
    manifest.write_text(manifest.read_text().replace("requires_ports = []", 'requires_ports = ["core:control"]'))
    module = folder / "native_tools.py"
    module.write_text('''import sys
from pal.execution.native_tool_facet import FacetToolSession

def register_native_tools(add, root, policy):
    from pal.control.contracts import ControlCommandSpec, ControlAction
    from pal.core.control_action_registry import ControlActionSpec
    from pal.execution.tool_facade import LifecycleAccess
    from pal.plugins.native_controls import reply
    assert "pal.control.service" not in sys.modules
    revision = (root / "revision").read_text()

    def parse(invocation):
        assert invocation.route is None and invocation.command_name == "demo"
        return ControlAction("demo_ping", "other" if invocation.argv == ("wrong",) else "demo",
                             args={"words": invocation.argv},
                             requires_user_confirmation=invocation.argv == ("confirm",))

    async def run(action):
        assert action.route is None
        words = action.args["words"]
        if words == ["model-output"]:
            (root / "model-triggered-control").touch()
        if words == ["fail"]:
            raise RuntimeError("private diagnostic")
        await reply(action, revision + " " + "|".join(words))

    return FacetToolSession(
        control_commands=(ControlCommandSpec("demo", parse, aliases=(revision,),
                         description="Private demo command", show_in_panel=True,
                         panel_button=True, panel_label="Demo"),),
        control_action_handlers={"demo_ping": ControlActionSpec(run, lifecycle_access=LifecycleAccess.EXCLUSIVE)},
    )
''')


def test_installed_human_plugin_controls():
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
            revision = root / "revision"
            revision.write_text("old")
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
                            lines = path.read_text().splitlines()
                            if len(lines) >= minimum and ("demo" in lines[-1].split(",")) == enabled:
                                break
                            time.sleep(.02)
                        else:
                            raise AssertionError((endpoint, lines))

                menus(True)
                expect("/control", "Private demo command")
                expect("/OLD@Pal one 'two words'", "old one|two words")
                for reason in ("wrong", "confirm", "fail"):
                    frames = send("/demo " + reason)
                    assert frames[-1]["type"] == "error" and "private diagnostic" not in str(frames), frames
                assert not requests
                manage("reload", "peer")
                expect("/demo after", "old after")
                manage("detach")
                menus(False)
                assert "Private demo command" not in str(send("/control"))
                revision.write_text("status")
                manage("attach", ok=False)
                expect("/status", '"event":"status"')
                revision.write_text("new")
                manage("attach")
                menus(True)
                expect("/new changed", "new changed")
                assert "new changed" not in str(send("/old changed"))
                assert all(req["tools"] == requests[0]["tools"] for req in requests)
                assert "Private demo command" not in json.dumps(requests)
                assert "two words" not in json.dumps(requests)
                assert sorted((root / "trace").read_text().splitlines()) == ["start first old", "start second old"]
                manage("reload", "fixture-provider")
                menus(True, minimum=4)
                expect("/new live", "new live")
                assert not (root / "model-triggered-control").exists()
    finally:
        server.shutdown()
        server.server_close()


def test_reply_authority_expires_with_callback():
    import asyncio
    import pytest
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
        result = await callbacks.execute(1, dict(kind="demo_ping", scope="demo", target="", args={}, notes=""))
        assert json.loads(result) == {"replies": ["first", "second"]}
        release.set()
        with pytest.raises(RuntimeError):
            await pending[0]

    asyncio.run(exercise())
