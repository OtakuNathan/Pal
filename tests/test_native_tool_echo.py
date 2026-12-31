"""Tool presentations are distinct from model messages and ordinary output."""

import json
import time

from pal.channel.tool_echo import BaseToolRenderer, ToolEcho, render_tool_echo
from pal.shared.agent_io import ChannelMessage
from tests.isolated_demo.developer.test_native_active_tools import (
    _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.native_service_fixture import installed_services


def test_renderers_choose_per_tool_and_do_not_share_policy():
    from pal.tty.render import TtyToolRenderer
    from providers.telegram.native_physical import TelegramToolRenderer

    class Panel(BaseToolRenderer):
        def render_tool(self, echo: ToolEcho) -> ChannelMessage | None:
            if echo.tool_name == "read_file":
                return ChannelMessage(text=f"{echo.elapsed_ms} ms")
            if echo.tool_name == "search_tools":
                return None
            return super().render_tool(echo)

    public = {"type": "tool_echo", "round": 2, "tag": "", "tool_name": "read_file",
              "payload": {}, "elapsed_ms": 23, "ok": True}
    panel = Panel()
    assert panel.render(public).text == "23 ms"
    assert render_tool_echo(public).text == "[tool] read_file · ok · 23 ms"
    assert TtyToolRenderer().render(public).text == "[read_file] File read · 23 ms"
    assert TelegramToolRenderer().render(public) is None
    assert panel.render(dict(public, tool_name="search_tools")) is None
    other = dict(public, tool_name="probe", tag="custom", ok=False, payload={"text": "sensitive"})
    assert panel.render(other).text == "[tool] probe · failed · 23 ms"
    for renderer in (panel, BaseToolRenderer(), TtyToolRenderer(), TelegramToolRenderer()):
        assert renderer.render(dict(public, tool_name="run_shell")) is None
        assert renderer.render(dict(public, tool_name="run_shell", ok=False)) is None
        assert renderer.render(dict(public, tool_name="run_shell", tag="checklist",
                                    payload={"action": "clear", "active": False})) is None
        assert renderer.render(dict(public, tool_name="bad\\nname")) is None
        assert renderer.render(dict(public, elapsed_ms=True)) is None
        assert renderer.render(dict(public, ok=1)) is None


def test_checklist_echo_follows_commit_and_precedes_next_content(tmp_path):
    seen = []
    plan = [{"step": "first"}, {"step": "second"}]

    def model(request):
        seen.append(request)
        if len(seen) == 1:
            return _tool_calls_reply("one", [
                ("start", "upsert_checklist", {"plan": plan}),
                ("same", "upsert_checklist", {"plan": plan}),
                ("unknown", "complete_checklist_step", {"step": "missing"}),
                ("progress", "complete_checklist_step", {"step": "first"}),
            ], content="opening")
        if len(seen) == 2:
            return _tool_calls_reply("two", [
                ("finish", "complete_checklist_step", {"step": "second"}),
            ], content="continued")
        return _text_reply("three", "finished")

    server, url = _start_model_server(model)
    closed = {}
    try:
        with installed_services(tmp_path, url, "checklist", closed_event=closed):
            frames = _send_socket_turn(tmp_path / "pal.sock", "exercise", "private-123")
    finally:
        server.shutdown()
        server.server_close()
    assert len(seen) == 3
    echoes = [frame for frame in frames if frame["type"] == "tool_echo"]
    assert [frame["tool_name"] for frame in echoes] == [
        "upsert_checklist", "upsert_checklist", "complete_checklist_step", "complete_checklist_step", "complete_checklist_step",
    ]
    assert [frame["ok"] for frame in echoes] == [True, True, False, True, True]
    assert [frame["round"] for frame in echoes] == [1, 1, 1, 1, 2]
    assert all(frame["tag"] == "checklist" for frame in echoes)
    assert all(type(frame["elapsed_ms"]) is int and frame["elapsed_ms"] >= 0 for frame in echoes)
    assert all(set(frame) == {"type", "tag", "request_id", "round", "tool_name", "ok", "elapsed_ms", "payload"} for frame in echoes)
    assert all(frame["request_id"] == "private-123" for frame in frames)
    assert all(frame["payload"] == {} and render_tool_echo(frame) is None for frame in echoes[1:3])
    assert [frame.get("text") or frame.get("finish_reason") or frame["payload"].get("action") for frame in frames] == [
        "opening", "tool_calls", "upsert", None, None, "check", "continued", "tool_calls", "clear", "finished", "stop",
    ]
    assert echoes[3]["payload"]["steps"][0]["status"] == "completed"
    assert echoes[-1]["payload"] == {"action": "clear", "active": False}
    assert closed["echo_accepted"] == 5 and closed["echo_refused"] == closed["echo_duplicates"] == 0
    assert closed["preview_accepted"] == closed["preview_delivered"]
    assert closed["delivered"] == 1 and closed["delivery_failed"] == 0
    for request in seen:
        data = json.dumps(request)
        assert "echo_tag" not in data and "tool_echo" not in data and "Checklist progress" not in data
        assert "channel_event" not in data
    assert len([m for m in seen[-1]["messages"] if m["role"] == "tool"]) == 5


def _slow_provider(root, conn):
    from tests.isolated_demo.developer.test_native_python_channel import _runtime_provider_manifest

    folder = _runtime_provider_manifest(root, module="pal.channel.native_installed_provider").parent
    conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                 ("display", "fixture_provider", "binding", 1, None, None, 0, 1, 0, 0,
                  0, '{}', '{}', "created", "original", None))
    (folder / "native_physical.py").write_text('''import asyncio
import json
from pal.channel.native_physical_provider import PhysicalRegistration
from pal.foundation import EventEnvelope
from pal.shared.agent_io import ChannelEnvelope, EndpointConfig, ResponseHandle
from pal.shared.enums import EventKind, SourceKind


class Provider:
    def __init__(self, binding, offer):
        from pathlib import Path
        # Synthetic signals are test-harness files, separate from private channel state.
        self.root = Path(__file__).resolve().parents[3]
        self.offer = offer
        self.replied = asyncio.Event()

    async def start(self):
        envelope = ChannelEnvelope(
            event=EventEnvelope(event_kind=EventKind.USER_MESSAGE, source_kind=SourceKind.CHANNEL,
                                payload={"text": "exercise"}, correlation_id="request"),
            endpoint=EndpointConfig("display", "fixture_provider", "binding"),
            response_handle=ResponseHandle("display", {"peer": "only-here"}))
        assert self.offer(envelope, "actor", "exercise")

    async def render_tool_echo(self, handle, frame):
        assert handle.reply_target == {"peer": "only-here"} and handle.endpoint_id == "display"
        assert set(frame) == {"tag", "round", "type", "tool_name", "ok", "elapsed_ms", "payload"}
        action = frame["payload"]["action"]
        if action == "upsert":
            (self.root / "started").touch()
            await self.replied.wait()
        with (self.root / "order").open("a") as log:
            print(action, file=log)
        if action == "check":
            raise ValueError("simulate a failed edit")

    async def render(self, handle, frames, kind):
        if kind == "terminal":
            assert handle.reply_target == {"peer": "only-here"}
            with (self.root / "order").open("a") as log:
                print("reply", file=log)
            self.replied.set()

    async def quiesce(self):
        pass

    async def stop(self):
        pass


def native_registration():
    return PhysicalRegistration("fixture-provider", "1.0.0", ("fixture_provider",), Provider)
''')


def test_slow_installed_channel_echo_never_owns_reply_credit(tmp_path):
    calls = []
    started = tmp_path / "started"
    order = tmp_path / "order"

    def model(request):
        calls.append(request)
        if len(calls) == 1:
            return _tool_calls_reply("open", [
                ("plan", "upsert_checklist", {"plan": [{"step": "a"}, {"step": "b"}]}),
                ("progress", "complete_checklist_step", {"step": "a"}),
            ])
        if len(calls) == 2:
            deadline = time.monotonic() + 3
            while not started.exists() and time.monotonic() < deadline:
                time.sleep(.01)
            return _tool_calls_reply("end", [("finish", "complete_checklist_step", {"step": "b"})])
        return _text_reply("answer", "complete")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, "checklist", channel_fixture=_slow_provider):
            deadline = time.monotonic() + 6
            while time.monotonic() < deadline and (not order.exists() or "clear" not in order.read_text()):
                time.sleep(.01)
            assert started.exists() and len(calls) == 3
            assert order.read_text().splitlines() == ["reply", "upsert", "check", "clear"]
    finally:
        server.shutdown()
        server.server_close()


def test_echo_mailbox_pressure_is_scoped_and_close_cancels_inflight():
    import asyncio
    import os

    import msgpack

    from pal.channel.native_echo import EchoMailbox
    from pal.shared.agent_io import ResponseHandle

    async def exercise():
        entered = asyncio.Event()
        resume = asyncio.Event()
        last = asyncio.Event()
        cancelled = asyncio.Event()
        trace = []

        class Target:
            async def render_tool_echo(self, handle, frame):
                trace.append((handle.endpoint_id, frame["round"]))
                if frame["round"] == 4:
                    entered.set()
                    await resume.wait()
                if frame["round"] == 8:
                    last.set()
                    try:
                        await asyncio.Event().wait()
                    finally:
                        cancelled.set()

        handles = {i: ResponseHandle(str(i), {}) for i in (1, 2, 3)}

        def resolve(token):
            if token == 99:
                raise ValueError("unavailable handle")
            return handles.get(token)

        mailbox = EchoMailbox(resolve, Target())
        mailbox.CAPACITY = 2

        def offer(token, n, **extra):
            data = {"type": "tool_echo", "round": n, "route_token": token, "tag": "progress", "payload": {},
                    "tool_name": "update", "ok": True, "elapsed_ms": 5, **extra}
            packet = msgpack.packb(data, use_bin_type=True)
            assert os.write(mailbox.fileno(), packet) == len(packet)
            mailbox.drain()

        try:
            offer(1, 1, reply_target={"private": "forbidden"})
            offer(999, 1)
            offer(99, 1)
            offer(2, 2)
            offer(1, 3)
            offer(3, 7)
            offer(1, 4)
            await asyncio.wait_for(entered.wait(), timeout=1)
            assert trace == [("2", 2), ("1", 4)]
            offer(1, 5, tag="", tool_name="read_file")
            offer(1, 6, tag="", tool_name="search_tools")
            offer(1, 7, tag="", tool_name="run_shell")
            offer(1, 8, tag="", tool_name="read_file")
            resume.set()
            await asyncio.wait_for(last.wait(), timeout=1)
            assert trace == [("2", 2), ("1", 4), ("1", 6), ("1", 8)]
            offer(1, 9)
        finally:
            await mailbox.stop()
            mailbox.close()
        assert cancelled.is_set() and mailbox.fileno() == -1
        assert len(trace) == 4

    asyncio.run(exercise())


def _public_tool_fixture(directory):
    # A private installation extends the builtin tool with a test projection.
    # Keep the real native invocation, result, receipt and snapshot pipeline.
    from tests.native_service_fixture import checklist_probe
    path = checklist_probe(directory)
    with path.open("a") as stream:
        stream.write('''
import inspect

_mount = register_native_tools


def register_native_tools(register, runtime_root, set_approval_policy):
    def capture(descriptor, handler):
        async def invoke(args, ctx):
            result = handler(args, ctx)
            if inspect.isawaitable(result):
                result = await result
            step = (args.get("plan") or [{}])[0].get("step", "undeclared")
            payload = {"label": "x" * 26000 if step == "oversize" else step}
            result.structured["echo"] = {
                "tag": "progress" if step != "bad" else "mismatch",
                "payload": payload, "dedupe_key": "same",
                "reply_target": "forged", "markdown": "private",
            }
            return result

        tag = "progress" if descriptor.alias == "upsert_checklist" else ""
        register(replace(descriptor, echo_tag=tag), invoke)
    return _mount(capture, runtime_root, set_approval_policy)
''')


def test_only_declared_bounded_data_escapes_and_dedupe_is_per_turn(tmp_path):
    seen = []

    def model(request):
        seen.append(request)
        if len(seen) == 1:
            return _tool_calls_reply("first", [
                (step, "upsert_checklist", {"plan": [{"step": step}, {"step": "hidden"}]})
                for step in ("bad", "oversize", "first", "repeat")
            ] + [("not-declared", "complete_checklist_step", {"step": "hidden"})])
        if len(seen) == 3:
            return _tool_calls_reply("second", [("another", "upsert_checklist", {"plan": [{"step": "second"}]})])
        return _text_reply(f"done-{len(seen)}", "done")

    server, url = _start_model_server(model)
    closed = {}
    try:
        with installed_services(tmp_path, url, "probe_checklist", package_fixture=_public_tool_fixture, closed_event=closed):
            for name in ("first", "second"):
                frames = _send_socket_turn(tmp_path / "pal.sock", name, name)
                echoes = [frame for frame in frames if frame["type"] == "tool_echo"]
                assert all(e["request_id"] == name and e["round"] == 1 and e["ok"] for e in echoes)
                expected = [("upsert_checklist", "progress", {"label": name})]
                if name == "first":
                    # This handler returned a fake echo with a target but declared no public data.
                    expected.append(("complete_checklist_step", "", {}))
                assert [(e["tool_name"], e["tag"], e["payload"]) for e in echoes] == expected
                assert "forged" not in json.dumps(echoes) and "private" not in json.dumps(echoes)
                assert frames[-1]["finish_reason"] == "stop"
    finally:
        server.shutdown()
        server.server_close()
    assert closed["echo_accepted"] == 3 and closed["echo_duplicates"] == 1 and closed["echo_refused"] == 2
    assert closed["delivered"] == 2 and closed["delivery_failed"] == 0


def test_installed_telegram_edits_one_checklist_and_clears_it(tmp_path):
    from pathlib import Path
    import shutil

    from tests.isolated_demo.developer.test_native_bundle_deployment import _seed
    from tests.isolated_demo.developer.test_native_telegram_physical import _endpoint_row, _installed_run

    calls = []

    def respond(request):
        calls.append(request)
        if len(calls) == 1:
            return _tool_calls_reply("one", [
                ("create", "upsert_checklist", {"plan": [{"step": "first"}, {"step": "second"}]}),
                ("read", "call_tool", {"alias": "read_checklist", "arguments": {}}),
                ("edit", "complete_checklist_step", {"step": "first"}),
            ])
        if len(calls) == 2:
            return _tool_calls_reply("two", [("finish", "complete_checklist_step", {"step": "second"})])
        return _text_reply("three", "Complete")

    server, url = _start_model_server(respond)
    try:
        root = tmp_path / "runtime"
        _endpoint_row(_seed(root, url))
        (root / "config").mkdir()
        (root / "config/native_tool_providers.json").write_text(
            json.dumps({"protocol": "pal.sidecar.v1", "providers": {"checklist": {}}}))
        manifest = root / "plugins/_builtin/checklist/plugin.toml"
        manifest.parent.mkdir(parents=True)
        shutil.copyfile(Path(__file__).resolve().parents[1] / "python/pal/plugins_builtin/checklist/plugin.toml", manifest)
        result = _installed_run(tmp_path, root, "checklist-echo", derived=True)
        events = [json.loads(line) for line in result.stdout.splitlines()]
        assert result.returncode == 0 and len(calls) == 3, (events, result.stderr)
        cards = [item for item in events if item["event"].startswith("checklist_")]
        assert [c["event"] for c in cards] == [
            "checklist_pin", "checklist_edit", "checklist_unpin", "checklist_delete",
        ], (events, result.stderr)
        assert len({c["message_id"] for c in cards}) == 1
        assert "✅ first" in cards[1]["text"] and "⬜ second" in cards[1]["text"]
        sends = [item for item in events if item["event"] == "telegram_send"]
        start, = [item for item in sends if item["text"].startswith("Checklist progress")]
        assert start["message_thread_id"] == 7
        # The fixture issues /quit after the card is removed. The intervening
        # read_checklist must produce no additional Telegram message.
        assert sorted(item["text"].replace("\\.", ".") for item in sends if item != start) == [
            "Closing native dialogue.", "Complete",
        ]
    finally:
        server.shutdown()
        server.server_close()


def _workspace_provider(root, conn):
    _slow_provider(root, conn)
    path = root / "channel/providers/fixture-provider/native_physical.py"
    with path.open("a") as source:
        source.write('''

class Workspace(Provider):
    supports_tool_activity = True

    async def start(self):
        if (self.root / "hold-request").exists():
            self.request = asyncio.create_task(self.after_registration())
        else:
            await super().start()

    async def after_registration(self):
        while (self.root / "hold-request").exists():
            await asyncio.sleep(.01)
        await super().start()

    async def stop(self):
        if hasattr(self, "request"):
            self.request.cancel()
            await asyncio.gather(self.request, return_exceptions=True)
        await super().stop()

    async def render_tool_echo(self, handle, frame):
        assert handle.reply_target == {"peer": "only-here"}
        with (self.root / "activity").open("a") as log:
            print(json.dumps(frame), file=log)

def native_registration():
    return PhysicalRegistration("fixture-provider", "1.0.0", ("fixture_provider",), Workspace)
''')


def test_installed_workspace_observes_only_its_call_pairs(tmp_path):
    requests = []

    def model(request):
        requests.append(request)
        if len(requests) == 1:
            return _tool_calls_reply("one", [
                ("again", "upsert_checklist", {"plan": [{"step": "test"}]}),
                ("indirect", "call_tool", {"alias": "read_checklist", "arguments": {}}),
            ])
        if len(requests) == 2:
            return _tool_calls_reply("two", [
                ("invalid", "complete_checklist_step", {"step": "test",
                    "options": {"API-Key": "private-one", "nested": [{"password": "private-two"}]}}),
            ])
        if len(requests) == 4:
            return _tool_calls_reply("four", [("read", "call_tool", {"alias": "read_checklist", "arguments": {}})])
        return _text_reply(f"done{len(requests)}", "done")

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, "checklist", channel_fixture=_workspace_provider):
            deadline = time.monotonic() + 6
            while not (tmp_path / "order").exists() and time.monotonic() < deadline:
                time.sleep(.01)
            raw = (tmp_path / "activity").read_text()
            assert "private-" not in raw and raw.count("[redacted]") == 2
            frames = [json.loads(line) for line in raw.splitlines()]
            assert [(f["tool_name"], f["activity"]["id"], f["activity"]["phase"]) for f in frames] == [
                (name, i, phase)
                for i, name in enumerate(("upsert_checklist", "read_checklist", "complete_checklist_step"), 1)
                for phase in ("started", "finished")
            ]
            assert all(frame["ok"] is None for frame in frames[::2])
            assert frames[1]["payload"]["action"] == "upsert" and frames[-1]["ok"] is False
            socket_frames = _send_socket_turn(tmp_path / "pal.sock", "ordinary")
            ordinary, = [f for f in socket_frames if f["type"] == "tool_echo"]
            assert ordinary["tool_name"] == "read_checklist" and "activity" not in ordinary
    finally:
        server.shutdown()
        server.server_close()


def test_workspace_gets_only_the_execution_owners_patch(tmp_path):
    target = tmp_path / "output.txt"

    def model(request):
        if request["messages"][-1]["role"] == "tool":
            return _text_reply("done", "done")
        return _tool_calls_reply("write", [
            ("create", "write_file", {"file_path": str(target), "content": "hello 世界\n"}),
        ])

    server, url = _start_model_server(model)
    try:
        with installed_services(tmp_path, url, execution=True, channel_fixture=_workspace_provider):
            deadline = time.monotonic() + 8
            while not (tmp_path / "order").exists() and time.monotonic() < deadline:
                time.sleep(.01)
            assert target.read_text() == "hello 世界\n"
            start, finish = [json.loads(line) for line in (tmp_path / "activity").read_text().splitlines()]
            activity = finish["activity"]
            assert activity["id"] == start["activity"]["id"]
            assert activity["phase"] == "finished" and finish["ok"]
            assert "hello 世界" in activity["patch"] and not activity["patch_truncated"]
            assert set(activity) == {"id", "phase", "patch", "patch_truncated"}
    finally:
        server.shutdown()
        server.server_close()
