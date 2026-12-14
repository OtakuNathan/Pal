"""RAII subscriptions through the native generation and the physical Portal."""
import json
from pathlib import Path
from queue import Empty
import tempfile
import threading

import pytest

from pal.execution import native_tool_facet as facet
from pal.shared.native_observations import post_core_observation


ENTRY = "pal.community.panel.native_tools"
CANDIDATE = ("panel", "1", True, (), False, True)
SOURCE = '''
class Panel:
    plugin_id = "panel"
    version = "1"

    def start(self, scope):
        self.box = scope.subscribe_core_events({"turn.start", "panel.pulse"}, max_pending=3)
        self.bus = scope.context.turn_event_bus
        def callback(topic, payload):
            self.log("callback " + topic)
        self.bus.subscribe("panel.pulse", callback)
        self.bus.subscribe("turn.start", callback)
        scope.defer(lambda: self.log("close"))
        scope.defer(lambda: self.bus.unsubscribe("panel.pulse", callback))
        self.log("start")
        if (self.root / "refuse").exists():
            raise RuntimeError("refused")

    def log(self, text):
        with (self.root / "audit").open("a") as f:
            print(text, file=f)


def build_plugin(context):
    instance = Panel()
    instance.root = context.runtime_root
    return instance
'''


def install(root: Path):
    path = root / "plugins/community/panel"
    path.mkdir(parents=True)
    (path / "plugin.toml").write_text("""plugin_id = "panel"
module_id = "panel"
entrypoint = "panel_runtime"
version = "1"
lifecycle_protocol = "raii.v1"
enabled_by_default = true
requires_plugins = []
requires_ports = []
subscribed_events = ["turn.start"]
""")
    (path / "panel_runtime.py").write_text(SOURCE)
    return {"panel": "panel_runtime"}


def release(root, gen):
    ack = threading.Event()
    results = []

    def done(code):
        results.append(code)
        ack.set()
        return True

    assert facet.start_release_tool_generation(str(root), gen, done) == 0
    assert ack.wait(5) and results == [0]


def post(root, topic, event):
    assert post_core_observation(str(root), json.dumps({"topic": topic, "event": event})) == 1


def test_private_until_published_then_exact_withdrawal(tmp_path):
    root = str(tmp_path)
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"observation_plugins": install(tmp_path)}))
    snapshot = {"turns": [], "failures": [], "safe_modes": [], "sleeping": False}
    post(root, "runtime.snapshot", snapshot)
    assert facet.open_installed_tool_facet(root, "", (CANDIDATE,)) == 0
    session = facet._SESSIONS[root]

    def stage(base, gen, attach):
        return json.loads(facet.stage_tool_generation(root, base, gen, ENTRY, attach))

    try:
        assert json.loads(facet.describe_tool_facet(root))["manageable"] == ["panel"]
        box = session.close_callbacks[ENTRY]._instance.box
        assert box.get(timeout=2) == ("runtime.snapshot", snapshot)
        post(root, "panel.pulse", {"n": 1})
        assert box.get(timeout=2) == ("panel.pulse", {"n": 1})
        assert stage(1, 2, False)["ok"]
        release(root, 1)
        assert box.closed
        assert stage(2, 3, True)["ok"]
        unpublished = session.close_callbacks[ENTRY]._instance.box
        post(root, "panel.pulse", {"n": 2})
        release(root, 3)
        assert unpublished.closed
        with pytest.raises(Empty):
            unpublished.get(timeout=0)
        (tmp_path / "refuse").touch()
        assert stage(2, 4, True)["rollback"]
        release(root, 4)
        (tmp_path / "refuse").unlink()
        assert stage(2, 5, True)["ok"]
        box = session.close_callbacks[ENTRY]._instance.box
        assert not box.active
        release(root, 2)
        assert box.get(timeout=2) == ("runtime.snapshot", snapshot)
        post(root, "panel.pulse", {"n": 3})
        assert box.get(timeout=2) == ("panel.pulse", {"n": 3})
    finally:
        assert facet.close_tool_facet(root) == 0
    assert box.closed
    assert (tmp_path / "audit").read_text().splitlines() == [
        "start", "callback panel.pulse", "close", "start", "close",
        "start", "close", "start", "callback panel.pulse", "close",
    ]


def test_resident_observer_reload():
    from tests.native_service_fixture import installed_services
    from tests.isolated_demo.developer.test_native_active_tools import (
        _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
    )
    requests = []

    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            return _tool_calls_reply("first", [("reload", "call_tool", {"name": "manage_plugin", "args": {
                "name": "panel", "operation": "reload"}})])
        return _text_reply(str(len(requests)), "Finished.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(prefix="obs-") as tmp:
            root = Path(tmp)
            with installed_services(root, url, management=True, observation_plugins=install(root)):
                for i in range(2):
                    frames = _send_socket_turn(root / "pal.sock", "check", f"user-{i}")
                    assert frames[-1]["type"] == "llm_done", frames
            assert (root / "audit").read_text().splitlines() == [
                "start", "callback turn.start", "close", "start", "callback turn.start", "close"]
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("configured,enabled", [(False, True), (True, False)])
def test_inactive_observers_never_import(tmp_path, configured, enabled):
    mapping = install(tmp_path)
    (tmp_path / "plugins/community/panel/panel_runtime.py").write_text(
        'raise AssertionError("should never import")'
    )
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(
        json.dumps({"observation_plugins": mapping if configured else {}})
    )
    row = (*CANDIDATE[:2], enabled, *CANDIDATE[3:])
    root = str(tmp_path)
    assert facet.open_installed_tool_facet(root, "", (row,)) == 0
    try:
        manifest = json.loads(facet.describe_tool_facet(root))
        assert manifest["manageable"] == (["panel"] if configured else [])
        assert not manifest["tools"]
    finally:
        assert facet.close_tool_facet(root) == 0


def test_observer_preference_survives_restart_without_channel_metadata():
    import sqlite3

    from tests.native_service_fixture import installed_services
    from tests.isolated_demo.developer.test_native_active_tools import (
        _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
    )
    requests = []

    def respond(req):
        requests.append(req)
        n = len(requests)
        if n in (1, 3):
            op = "disable" if n == 1 else "enable"
            return _tool_calls_reply(op, [(op, "call_tool", {"name": "manage_plugin", "args": {
                "name": "panel", "operation": op}})])
        return _text_reply(f"done-{n}", "Finished.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(prefix="obs-") as tmp:
            root = Path(tmp)
            config = install(root)
            for i in range(2):
                with installed_services(root, url, management=True, observation_plugins=config, restart=i > 0):
                    if i:
                        assert (root / "audit").read_text().splitlines() == ["start", "callback turn.start", "close"]
                    frames = _send_socket_turn(root / "pal.sock", "check", f"check-{i}")
                    assert frames[-1]["type"] == "llm_done", frames
                with sqlite3.connect(root / "pal.sqlite3") as db:
                    assert db.execute(
                        "SELECT enabled,filesystem_path,config_blob FROM plugin_bundles WHERE plugin_id='panel'"
                    ).fetchone() == (i, str(root / "plugins/community/panel"), "{}")
            assert (root / "audit").read_text().splitlines() == [
                "start", "callback turn.start", "close", "start", "close"]
    finally:
        server.shutdown()
        server.server_close()


def test_resident_panel_observes_round_usage_and_each_tool():
    from tests.native_service_fixture import installed_services
    from tests.isolated_demo.developer.test_native_active_tools import (
        _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
    )

    requests = []

    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            reply = _tool_calls_reply("first", [
                (call_id, "call_tool", {"name": "manage_plugin", "args": {
                    "name": "panel", "operation": "attach"}})
                for call_id in ("one", "two")
            ])
        else:
            reply = _text_reply("done", "Finished.")
        reply["usage"]["prompt_tokens_details"] = {"cached_tokens": 10}
        return reply

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(prefix="obs-") as tmp:
            root = Path(tmp)
            config = install(root)
            path = root / "plugins/community/panel/panel_runtime.py"
            path.write_text(SOURCE.replace('        self.log("start")', '''
        import json
        def observe(topic, event):
            if topic == "turn.tool_call_before":
                late = self.bus.open_subscription({"turn.end"})
                initial, state = late.get(timeout=1)
                late.close()
                assert initial == "runtime.snapshot"
            else:
                state = self.bus.snapshot()
            self.log(json.dumps([topic, event, state]))
        for topic in ("runtime.snapshot", "turn.start", "turn.end",
                      "turn.tool_call_before", "turn.tool_call_after"):
            self.bus.subscribe(topic, observe)
'''))
            with installed_services(root, url, management=True, observation_plugins=config):
                frames = _send_socket_turn(root / "pal.sock", "private input", "check")
                assert frames[-1]["type"] == "llm_done", frames
            rows = [json.loads(line) for line in (root / "audit").read_text().splitlines()
                    if line.startswith("[")]
            assert [item[0] for item in rows] == [
                "runtime.snapshot", "turn.start", "turn.tool_call_before", "turn.tool_call_after",
                "turn.tool_call_before", "turn.tool_call_after", "turn.end",
            ]
            assert "private input" not in json.dumps(rows)
            assert '"args"' not in json.dumps(rows)
            assert rows[0][1]["model"]["model_id"] == "offline"
            assert rows[0][1]["model"]["context_window"] == 65536
            assert "cache_hit_rate" not in rows[0][1]["model"]
            for index, (_, event, state) in enumerate(rows[2:6]):
                assert event["round"] == 1
                assert event["tool_count"] == 1 + index // 2
                assert event["component"] == "manage_plugin"
                assert state["model"] == event["model"]
                assert state["model"]["successful_request_count"] == 1
                assert state["model"]["cache_hit_rate"] == .5
                turn, = state["turns"]
                if index % 2:
                    assert "tool" not in turn
                else:
                    assert turn["tool"]["call_id"] == event["call_id"]
            _, end, state = rows[-1]
            assert state["turns"] == []
            assert end["round"] == end["tool_count"] == 2
            assert end["model"]["successful_request_count"] == 2
            assert end["model"]["latest_input_tokens"] == 24
            assert end["model"]["latest_output_tokens"] == 10
            assert end["model"]["cache_hit_rate"] == pytest.approx(20 / 44)
    finally:
        server.shutdown()
        server.server_close()
