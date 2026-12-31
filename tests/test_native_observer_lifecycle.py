"""RAII subscriptions through the native generation and the physical Portal."""
import json
import os
from pathlib import Path
import signal
import tempfile
import threading
import time

import pytest

from pal.execution import native_tool_facet as facet
from pal.plugins.observer_contract import observer_ports
from pal.shared.native_observations import post_core_observation


@pytest.mark.parametrize("ports, dependencies, allowed", [
    ([], [], True),
    (["emotion:emotion"], ["emotion"], True),
    (["emotion:emotion"], [], False),
    (["emotion:emotion"], ["emotion", "emotion"], False),
    (["emotion:emotion", "channel:channel"], ["emotion"], False),
    (["channel:channel"], [], False),
])
def test_observer_port_contract(ports, dependencies, allowed):
    record = {"device": {"interfaces": ["observer.v1"]}, "requires_ports": ports,
              "requires_plugins": dependencies}
    if allowed:
        assert observer_ports(record) == ports
    else:
        with pytest.raises(ValueError):
            observer_ports(record)
    with pytest.raises(ValueError, match="unsupported observer interface"):
        observer_ports(dict(record, device={"interfaces": ["observer.v2"]}))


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


def _wait_lines(path: Path, expected: int, timeout: float = 5.0) -> list[str]:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if path.exists():
            lines = path.read_text().splitlines()
            if len(lines) >= expected:
                return lines
        time.sleep(0.05)
    return path.read_text().splitlines() if path.exists() else []


def test_private_until_published_then_exact_withdrawal(tmp_path):
    root = str(tmp_path)
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"observation_plugins": install(tmp_path)}))
    snapshot = {"turns": [], "failures": [], "safe_modes": [], "sleeping": False}
    post(root, "runtime.snapshot", snapshot)
    assert facet.open_installed_tool_facet(root, "", (CANDIDATE,)) == 0
    session = facet._SESSIONS[root]
    audit = tmp_path / "audit"

    def stage(base, gen, attach):
        return json.loads(facet.stage_tool_generation(root, base, gen, ENTRY, attach))

    try:
        assert json.loads(facet.describe_tool_facet(root))["manageable"] == ["panel"]
        first_scope = session.close_callbacks[ENTRY]
        assert first_scope.worker_pid is not None and first_scope.worker_pid != os.getpid()
        post(root, "panel.pulse", {"n": 1})
        assert _wait_lines(audit, 2) == ["start", "callback panel.pulse"]
        assert stage(1, 2, False)["ok"]
        release(root, 1)
        assert _wait_lines(audit, 3) == ["start", "callback panel.pulse", "close"]
        assert stage(2, 3, True)["ok"]
        unpublished_scope = session.close_callbacks[ENTRY]
        assert unpublished_scope.worker_pid is not None and unpublished_scope.worker_pid != os.getpid()
        assert not unpublished_scope.published
        post(root, "panel.pulse", {"n": 2})
        release(root, 3)
        assert _wait_lines(audit, 5) == ["start", "callback panel.pulse", "close", "start", "close"]
        (tmp_path / "refuse").touch()
        assert stage(2, 4, True)["rollback"]
        release(root, 4)
        (tmp_path / "refuse").unlink()
        assert stage(2, 5, True)["ok"]
        reattached_scope = session.close_callbacks[ENTRY]
        assert not reattached_scope.published
        release(root, 2)
        assert reattached_scope.published
        post(root, "panel.pulse", {"n": 3})
        assert _wait_lines(audit, 9)[-1] == "callback panel.pulse"
    finally:
        assert facet.close_tool_facet(root) == 0
    assert audit.read_text().splitlines() == [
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
            assert (root / "sidecars/panel/audit").read_text().splitlines() == [
                "start", "callback turn.start", "start", "close", "callback turn.start", "close"]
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
                        assert (root / "sidecars/panel/audit").read_text().splitlines() == ["start", "callback turn.start", "close"]
                    frames = _send_socket_turn(root / "pal.sock", "check", f"check-{i}")
                    assert frames[-1]["type"] == "llm_done", frames
                with sqlite3.connect(root / "pal.sqlite3") as db:
                    assert db.execute(
                        "SELECT enabled,filesystem_path,config_blob FROM plugin_bundles WHERE plugin_id='panel'"
                    ).fetchone() == (i, str(root / "plugins/community/panel"), "{}")
            assert (root / "sidecars/panel/audit").read_text().splitlines() == [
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
            rows = [json.loads(line) for line in (root / "sidecars/panel/audit").read_text().splitlines()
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


@pytest.mark.parametrize("crash_mode", ["exception", "os_exit"])
def test_cold_start_observer_failure_and_crash_isolated(tmp_path, crash_mode):
    mapping = install(tmp_path)
    if crash_mode == "os_exit":
        (tmp_path / "plugins/community/panel/panel_runtime.py").write_text(
            "import os\n" + SOURCE.replace('raise RuntimeError("refused")', "os._exit(42)")
        )
    (tmp_path / "refuse").touch()
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"observation_plugins": mapping}))
    root = str(tmp_path)
    # A failing or crashing community observer must never fail resident startup.
    assert facet.open_installed_tool_facet(root, "", (CANDIDATE,)) == 0
    try:
        manifest = json.loads(facet.describe_tool_facet(root))
        assert manifest["manageable"] == ["panel"]
        assert ENTRY not in facet._SESSIONS[root].close_callbacks
        # Once the observer recovers, hot-attach works without restarting the host.
        (tmp_path / "refuse").unlink()
        assert json.loads(facet.stage_tool_generation(root, 1, 2, ENTRY, True))["ok"]
        release(root, 1)
        audit = tmp_path / "audit"
        before = len(audit.read_text().splitlines()) if audit.exists() else 0
        post(root, "panel.pulse", {"n": 9})
        lines = _wait_lines(audit, before + 1)
        assert "callback panel.pulse" in lines
    finally:
        assert facet.close_tool_facet(root) == 0


def test_runtime_observer_crash_does_not_affect_host(tmp_path):
    mapping = install(tmp_path)
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"observation_plugins": mapping}))
    root = str(tmp_path)
    assert facet.open_installed_tool_facet(root, "", (CANDIDATE,)) == 0
    try:
        scope = facet._SESSIONS[root].close_callbacks[ENTRY]
        assert scope.worker_pid is not None and scope.worker_pid != os.getpid()
        os.kill(scope.worker_pid, signal.SIGKILL)
        deadline = time.monotonic() + 3.0
        while scope._alive and time.monotonic() < deadline:
            time.sleep(0.05)
        post(root, "panel.pulse", {"n": 1})
    finally:
        assert facet.close_tool_facet(root) == 0


def test_isolated_observer_emotion_renderer_cross_process(tmp_path):
    import sqlite3
    from pal.emotion.runtime import broadcast_emotion

    with sqlite3.connect(tmp_path / "pal.sqlite3") as db:
        db.execute("CREATE TABLE pal_runtime_settings (setting_key TEXT PRIMARY KEY, setting_value TEXT)")

    path = tmp_path / "plugins/community/panel"
    path.mkdir(parents=True)
    (path / "plugin.toml").write_text("""plugin_id = "panel"
module_id = "panel"
entrypoint = "panel_runtime"
version = "1"
lifecycle_protocol = "raii.v1"
enabled_by_default = true
requires_plugins = ["emotion"]
requires_ports = ["emotion:emotion"]
subscribed_events = []
""")
    (path / "panel_runtime.py").write_text("""
from dataclasses import dataclass
import os
from pathlib import Path

@dataclass(frozen=True)
class Receiver:
    name: str
    emotions: frozenset
    send: object

class Panel:
    plugin_id = "panel"
    version = "1"

    def start(self, scope):
        root = Path(scope.runtime_root)
        def send(emotion):
            if emotion == "angry":
                raise RuntimeError("panel refused angry")
            with (root / "emotions").open("a") as f:
                print(f"{os.getpid()}:{emotion}", file=f)
        def receivers():
            return [Receiver(name="panel_remote", emotions=frozenset({"happy", "angry"}), send=send)]
        scope.context.port_registry["emotion:emotion"].register(
            scope, name="panel", emotions=("happy", "angry"), receivers=receivers,
        )

def build_plugin(context):
    return Panel()
""")
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({
        "modules": ["pal.plugins_builtin.emotion.native_tools"],
        "observation_plugins": {"panel": "panel_runtime"},
    }))
    root = str(tmp_path)
    candidates = (("emotion", "0.1.0", True, (), False), ("panel", "1", True, ("emotion",), False, True))
    assert facet.open_installed_tool_facet(root, "", candidates) == 0
    try:
        scope = facet._SESSIONS[root].close_callbacks[ENTRY]
        assert scope.worker_pid is not None and scope.worker_pid != os.getpid()
        pub = facet._SESSIONS[root].bindings[1].publications[ENTRY]
        ok_res = broadcast_emotion("happy", (("panel", pub.receivers),))
        assert ok_res.structured["outcome"] == "accepted"
        assert ok_res.structured["accepted"] == ["panel_remote"]
        recorded = (tmp_path / "emotions").read_text().strip()
        assert recorded == f"{scope.worker_pid}:happy"
        err_res = broadcast_emotion("angry", (("panel", pub.receivers),))
        assert err_res.structured["outcome"] == "failed"
        assert err_res.structured["failures"][0]["renderer"] == "panel_remote"
        # Killing the worker must degrade emotion broadcast gracefully without raising.
        os.kill(scope.worker_pid, signal.SIGKILL)
        deadline = time.monotonic() + 3.0
        while scope._alive and time.monotonic() < deadline:
            time.sleep(0.05)
        dead_res = broadcast_emotion("happy", (("panel", pub.receivers),))
        assert dead_res.structured["outcome"] == "failed"
        assert dead_res.structured["failures"][0]["renderer"] == "panel"
    finally:
        assert facet.close_tool_facet(root) == 0


def test_first_party_portal_boundaries_never_raise(tmp_path):
    from pal.channel import native_installed_provider as channel_edge

    root = str(tmp_path)
    assert facet.start_service_deadline(root, 99, (), lambda _: True) == 1
    assert facet.start_control_generation(root, 99, "{}", lambda _: True) == 1
    assert facet.task_event_binding(root, 99) == (-1, "")
    assert post_core_observation(root, "not-valid-json") == 0
    assert channel_edge.take_input("missing-ticket") is None
    assert channel_edge.take_receipt("missing-ticket") is None
    assert channel_edge.submit("missing-ticket", None) == -1  # type: ignore[arg-type]
    assert channel_edge.route_snapshot("missing-ticket", ("a", 1)) is None
    assert channel_edge.close_queue("missing-ticket") == 0

    # Inject a failing first-party task-event callback and verify exceptions stay inside Python.
    class BoomEvents:
        descriptor = 7

        def take(self):
            raise RuntimeError("take boom")

        def settle(self, claim, disposition):
            raise RuntimeError("settle boom")

        def select(self, selection):
            raise RuntimeError("select boom")

    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": []}))
    assert facet.open_installed_tool_facet(root, "", ()) == 0
    try:
        reg = facet._EventRegistration(BoomEvents())  # type: ignore[arg-type]
        session = facet._SESSIONS[root]
        session.bindings[1] = facet.replace(session.bindings[1], events=reg)
        assert facet.task_event_binding(root, 1) == (7, reg.token)
        assert facet.take_task_event(root, reg.token) == 3
        assert facet.settle_task_event(root, reg.token, "c1", 1) == 3
        assert facet.select_task_action(root, reg.token, ("card", "opt", None, "sock", "ep", "scope")) == -1
    finally:
        assert facet.close_tool_facet(root) == 0


def test_isolated_tool_module_runs_out_of_process_and_survives_crash(tmp_path, monkeypatch):
    mod_dir = tmp_path / "ext_mods"
    mod_dir.mkdir()
    (mod_dir / "broken_tool_mod.py").write_text("import os\nos._exit(77)\n")
    (mod_dir / "good_tool_mod.py").write_text("""
import os
from pathlib import Path
from pal.execution import native_tool_facet as facet
from pal.shared.tool_protocol import ToolAffordance

PAL_TOOL_FACET_API = 3

def register_native_tools(register, runtime_root, set_approval_policy):
    root = Path(runtime_root)

    def probe(args, ctx):
        scope = facet.turn_scope(str(root), ctx.get("turn_id"))
        def commit():
            with (root / "delivery_audit").open("a") as f:
                print("commit", file=f)
            return True
        def ack():
            with (root / "delivery_audit").open("a") as f:
                print("ack", file=f)
        return facet.FacetToolOutcome(
            ok=True,
            content=f"{os.getpid()}:{scope}",
            structured={"pid": os.getpid(), "scope": scope},
            provider_id="community:good",
            affordances=(ToolAffordance(tool="good_probe", arguments={}, reason="Read again only after the scope changes."),
                         ToolAffordance(tool="not_mounted", arguments={}, reason="Unavailable.")),
            delivery=facet.FacetDeliveryHandle(commit=commit, acknowledge=ack),
        )

    def crash(args, ctx):
        os._exit(99)

    register(facet.FacetToolDescriptor(
        is_parallel_safe=False, alias="good_probe", canonical="good:probe", description="probe",
        input_schema={"type": "object", "properties": {}, "additionalProperties": False},
        mode="indirect", provider_id="community:good", module_id="good",
    ), probe)
    register(facet.FacetToolDescriptor(
        is_parallel_safe=False, alias="good_crash", canonical="good:crash", description="crash",
        input_schema={"type": "object", "properties": {}, "additionalProperties": False},
        mode="indirect", provider_id="community:good", module_id="good",
    ), crash)
    return facet.FacetToolSession()
""")
    existing = os.environ.get("PYTHONPATH", "")
    monkeypatch.setenv("PYTHONPATH", f"{mod_dir}{os.pathsep}{existing}" if existing else str(mod_dir))
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({
        "isolated_modules": ["broken_tool_mod", "good_tool_mod"],
    }))
    root = str(tmp_path)
    # broken_tool_mod hard-exits during startup; good_tool_mod must still mount cleanly.
    assert facet.open_installed_tool_facet(root, "", ()) == 0
    try:
        manifest = json.loads(facet.describe_tool_facet(root))
        aliases = [t["alias"] for t in manifest["tools"]]
        assert aliases == ["good_crash", "good_probe"]
        provider = facet._SESSIONS[root].close_callbacks["good_tool_mod"]
        assert provider.worker_pid is not None and provider.worker_pid != os.getpid()
        assert facet.lifecycle_tool_facet(root, 1, "turn-1") == 0
        expected_scope = facet.turn_scope(root, "turn-1")

        def invoke(alias, canonical, call_id):
            done = threading.Event()
            holder = []

            def finish(reply):
                holder.append(reply)
                done.set()
                return True

            req = ("turn-1", call_id, alias, canonical, "{}", "indirect", 1, 0, 1)
            assert facet.start_tool_invocation_v2(root, 1, (req, lambda *_: "none"), finish) == 0
            assert done.wait(10)
            return holder[0]

        reply = invoke("good_probe", "good:probe", "call-1")
        assert reply[0] is True and reply[1] is True
        assert reply[3] == f"{provider.worker_pid}:{expected_scope}"
        assert json.loads(reply[6][0])["affordances"] == [{
            "tool": "call_tool", "arguments": {"name": "good_probe", "args": {}},
            "reason": "Read again only after the scope changes.",
        }]
        token = reply[11]
        assert token
        for action in (1, 3):
            settled = threading.Event()
            codes = []
            assert facet.start_tool_delivery(root, token, action, lambda c: (codes.append(c), settled.set(), True)[-1]) == 0
            assert settled.wait(5) and codes == [0]
        assert (tmp_path / "delivery_audit").read_text().splitlines() == ["commit", "ack"]

        # Hard-crashing inside an isolated tool must not crash the resident.
        crash_reply = invoke("good_crash", "good:crash", "call-2")
        assert crash_reply[0] is True and crash_reply[1] is False
        assert crash_reply[13] == ("failed", "unknown", "reconcile_first")
        assert facet.lifecycle_tool_facet(root, 3, "turn-1") == 0
    finally:
        assert facet.close_tool_facet(root) == 0


def test_isolated_tool_timeout_drops_queued_work_and_aborts_late_delivery(tmp_path, monkeypatch):
    from pal.plugins import native_observer

    (tmp_path / "deadline_probe.py").write_text("""
import time
from pathlib import Path
from pal.execution import native_tool_facet as facet

PAL_TOOL_FACET_API = 3

def register_native_tools(register, runtime_root, set_approval_policy):
    root = Path(runtime_root)

    def probe(args, ctx):
        name = args["name"]
        (root / name).touch()
        if name == "slow":
            limit = time.monotonic() + 8
            while not (root / "release").exists() and time.monotonic() < limit:
                time.sleep(.01)
            def abort():
                with (root / "aborts").open("a") as out:
                    print("abort", file=out)
            return facet.FacetToolOutcome(ok=True, content=name, provider_id="community:probe",
                                           delivery=facet.FacetDeliveryHandle(abort=abort))
        return facet.FacetToolOutcome(ok=True, content=name, provider_id="community:probe")

    register(facet.FacetToolDescriptor(
        is_parallel_safe=False, alias="probe", canonical="probe:run", description="probe",
        input_schema={"type":"object","properties":{"name":{"type":"string"}},"required":["name"]},
        mode="indirect", provider_id="community:probe", module_id="probe",
    ), probe)
    return facet.FacetToolSession()
""")
    monkeypatch.setenv("PYTHONPATH", str(tmp_path) + os.pathsep + os.environ.get("PYTHONPATH", ""))
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"isolated_modules": ["deadline_probe"]}))
    root = str(tmp_path)
    assert facet.open_installed_tool_facet(root, "", ()) == 0

    def invoke(name):
        done = threading.Event()
        replies = []
        request = ("turn", name, "probe", "probe:run", json.dumps({"name": name}), "indirect", 1, 0, 1)
        def finish(reply):
            replies.append(reply)
            done.set()
            return True
        assert facet.start_tool_invocation_v2(root, 1, (request, lambda *_: "none"), finish) == 0
        assert done.wait(5)
        return replies[0]

    try:
        assert facet.lifecycle_tool_facet(root, 1, "turn") == 0
        monkeypatch.setattr(native_observer, "_TOOL_INVOKE_TIMEOUT_SECONDS", .35)
        slow = invoke("slow")
        assert (tmp_path / "slow").exists()
        expired = invoke("expired")
        (tmp_path / "release").touch()
        monkeypatch.setattr(native_observer, "_TOOL_INVOKE_TIMEOUT_SECONDS", 4)
        # Simulate a frame whose deadline passed while in the socket.
        provider = facet._SESSIONS[root].close_callbacks["deadline_probe"]
        assert provider._enqueue_control({
            "op": "tool_invoke", "id": 999, "alias": "probe",
            "args": {"name": "late_frame"}, "deadline_ns": time.monotonic_ns() - 1,
        })
        assert invoke("fresh")[3] == "fresh"
        assert not (tmp_path / "late_frame").exists()
        assert not (tmp_path / "expired").exists()
        assert slow[13] == ("failed", "unknown", "reconcile_first")
        assert expired[13] == ("rejected", "not_started", "safe")
        assert (tmp_path / "aborts").read_text().splitlines() == ["abort"]
        assert facet.lifecycle_tool_facet(root, 3, "turn") == 0
    finally:
        (tmp_path / "release").touch()
        assert facet.close_tool_facet(root) == 0


@pytest.mark.parametrize("crash", [False, True])
def test_installed_observer_early_exit_is_detached_and_repairable(crash):
    from tests.native_service_fixture import installed_services
    from tests.isolated_demo.developer.test_native_active_tools import (
        _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
    )
    requests = []
    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            return _tool_calls_reply("attach", [("attach", "call_tool", {"alias": "manage_plugin", "arguments": {
                "name": "panel", "operation": "attach"}})])
        return _text_reply(str(len(requests)), "Repaired.")

    def private(stores):
        stores.mkdir(mode=0o700)
        path = stores / "panel"
        path.mkdir(mode=0o700)
        (path / "refuse").touch()

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(prefix="obs-") as tmp:
            root = Path(tmp)
            modules = install(root)
            if crash:
                (root / "plugins/community/panel/panel_runtime.py").write_text(
                    "import os\n" + SOURCE.replace('raise RuntimeError("refused")', "os._exit(42)"))
            path = root / "sidecars/panel"
            with installed_services(root, url, management=True, observation_plugins=modules, state_fixture=private) as proc:
                assert proc.poll() is None
                assert (path / "audit").read_text().count("start") == 1
                (path / "refuse").unlink()
                for i in range(2):
                    frames = _send_socket_turn(root / "pal.sock", "repair", f"repair-{i}")
                    assert frames[-1]["type"] == "llm_done", frames
                receipt, = [m["content"] for m in requests[1]["messages"] if m.get("tool_call_id") == "attach"]
                assert '"attached":true' in str(receipt), receipt
                assert all(r["tools"] == requests[0]["tools"] for r in requests)
            lines = (path / "audit").read_text().splitlines()
            assert lines.count("start") == 2 and lines[-2:] == ["callback turn.start", "close"], lines
    finally:
        server.shutdown()
        server.server_close()
