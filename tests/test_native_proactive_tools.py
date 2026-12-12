"""Proactive query parity, generation ownership and public socket lifecycle."""
import json
from pathlib import Path
import sqlite3
import tempfile

import pytest

from pal.execution import native_tool_facet as facet
from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _send_socket_turn, _start_model_server, _text_reply, _tool_calls_reply,
)
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.native_service_fixture import installed_services


MODULE = "pal.plugins_builtin.proactive.native_tools"
CANDIDATES = (("proactive", "1.0.0", True, (), True),)
ORACLE = """
import json, sys
from pathlib import Path
from pal.foundation import PalV2Database
from pal.proactive import (ProactiveManager, ProactiveRepository, ProactiveDefinition, ProactiveRunModel,
                           ProactiveDefinitionModel, ProactiveIntrospectionProvider)
from pal.shared import IntrospectionCall

root = Path(sys.argv[1])
db = PalV2Database(root / "pal.sqlite3")
db.initialize([ProactiveDefinitionModel, ProactiveRunModel])
repo = ProactiveRepository()
manager = ProactiveManager(repository=repo)
name = json.load(sys.stdin)
task = ProactiveDefinition(name, "Read the morning notes", method="Report briefly", out_channel_id="null",
                           schedule={"cadence": "once", "run_at_utc": "2025-07-01T09:00:00Z"})
manager.hydrate(task, next_due_at_utc="2025-07-01T09:00:00Z", persist=True)
for key, status in (("a", "completed"), ("b", "queued")):
    ProactiveRunModel.create(proactive_run_id=key, proactive_id=name, status=status, trigger_kind="scheduled",
                             started_at="2025-01-01T09:00:00Z", trigger_metadata={"background_protocol": 1})
provider = ProactiveIntrospectionProvider(manager)
results = {}
for alias, method, args in [
    ("inspect_proactive_status", provider.show, {}),
    ("list_proactive_tasks", provider.list, {}),
    ("read_proactive_task", provider.show_task, {"name": name}),
    ("list_proactive_runs", provider.list_runs, {"name": name, "limit": 1}),
]:
    results[alias] = [args, method(IntrospectionCall(name=alias, args=args)).structured]
print(json.dumps(results))
db.close()
"""


def _mount(root, name):
    from pal.plugins.settings import PluginSettings

    root.mkdir()
    expected = _legacy(root, ORACLE, name)
    PluginSettings(root).set("plugin.enabled:proactive", True)
    (root / "config").mkdir(exist_ok=True)
    (root / "config/native_tool_providers.json").write_text(json.dumps({"modules": [MODULE]}))
    assert facet.open_installed_tool_facet(str(root), "", CANDIDATES) == 0
    return expected


def _invoke(root, alias, args):
    tool, = [row for row in json.loads(facet.describe_tool_facet(str(root)))["tools"] if row["alias"] == alias]
    return facet.invoke_tool_facet(str(root), ("turn", "call", alias, tool["canonical"], json.dumps(args), tool["mode"], 0, 0, 1))


def test_proactive_queries_match_independent_python_and_isolate_roots(tmp_path):
    roots = [tmp_path / name for name in ("first", "second")]
    expected = [_mount(root, root.name) for root in roots]
    try:
        for root, baseline in zip(roots, expected, strict=True):
            tools = json.loads(facet.describe_tool_facet(str(root)))["tools"]
            assert {row["alias"] for row in tools} == set(baseline)
            for alias, (args, original) in baseline.items():
                reply = _invoke(root, alias, args)
                assert reply[:3] == (True, True, "ok"), reply
                actual = json.loads(reply[4])
                for value in (actual, original):
                    value.get("diagnostics", {}).pop("observed_at", None)
                if alias == "inspect_proactive_status":
                    original.update(degraded=True, dispatch_available=False)
                assert actual == original
            failed = _invoke(root, "read_proactive_task", {"name": "missing"})
            assert not failed[1] and "unknown_target" in failed[4]
            bad = _invoke(root, "list_proactive_runs", {"name": root.name, "limit": True})
            assert not bad[1] and "invalid_arguments" in bad[4]
    finally:
        for root in roots:
            assert facet.close_tool_facet(str(root)) == 0


def test_installed_proactive_query_lifecycle():
    requests = []
    read = ("list_proactive_tasks", {})
    actions = [read, ("manage_plugin", {"name": "proactive", "operation": "reload"}),
               ("read_proactive_task", {"name": "morning"}),
               ("manage_plugin", {"name": "proactive", "operation": "detach"}), read,
               ("manage_plugin", {"name": "proactive", "operation": "attach"}), read]

    def respond(req):
        index = len(requests)
        requests.append(req)
        if index >= len(actions):
            return _text_reply("end", "Checked.")
        name, args = actions[index]
        if name != read[0]:
            name, args = "call_tool", {"alias": name, "arguments": args}
        return _tool_calls_reply(f"op{index}", [(f"c{index}", name, args)])

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            _legacy(root, ORACLE, "morning")

            def rows():
                with sqlite3.connect(root / "pal.sqlite3") as conn:
                    return (list(conn.execute("SELECT * FROM proactive_definitions")),
                            list(conn.execute("SELECT * FROM proactive_runs ORDER BY proactive_run_id")))

            before = rows()
            with installed_services(root, url, "proactive", management=True):
                frames = _send_socket_turn(root / "pal.sock", "Inspect tasks.")
                assert "Checked." in str(frames), frames
            assert rows() == before
        assert len(requests) == len(actions) + 1
        assert all(req["tools"] == requests[0]["tools"] for req in requests)
        results = [_message_texts({"messages": [next(m for m in req["messages"] if m.get("tool_call_id") == f"c{i}")]})
                   for i, req in enumerate(requests[1:])]
        assert "morning" in results[0] and "morning" in results[6], results
        assert '"logical_unload_committed":true' in results[1] and "Report briefly" in results[2], results
        assert '"attached":false' in results[3] and "morning" not in results[4], results
        assert '"attached":true' in results[5], results
    finally:
        server.shutdown()
        server.server_close()


def test_missing_run_ledger_neither_publishes_tools_nor_creates_schema(tmp_path):
    from pal.plugins.settings import PluginSettings
    from pal.plugins_builtin.proactive.native_tools import register_service_native_tools
    from peewee import OperationalError

    _legacy(tmp_path, ORACLE, "missing-ledger")
    PluginSettings(tmp_path).set("plugin.enabled:proactive", True)
    with sqlite3.connect(tmp_path / "pal.sqlite3") as conn:
        conn.execute("DROP TABLE proactive_runs")
        with pytest.raises(OperationalError, match="proactive_runs"):
            register_service_native_tools(
                lambda *args, **kwargs: pytest.fail("published incomplete reader"),
                tmp_path, lambda policy: pytest.fail("installed policy before admission"),
            )
        assert not conn.execute("SELECT 1 FROM sqlite_master WHERE name='proactive_runs'").fetchall()


def test_installed_manager_recovers_scheduled_submission_after_lost_ack():
    import asyncio
    import os

    from pal.bunshin.capabilities import BunshinManagerProvider
    from pal.foundation import PalV2Database
    from pal.proactive import ProactiveDefinition, ProactiveManager, ProactiveRepository
    from pal.proactive.dispatch import dispatch_pending_run

    server, url = _start_model_server(lambda req: _text_reply("offline", "Checked."))
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            owner = PalV2Database(root / "pal.sqlite3")
            try:
                repository = ProactiveRepository(owner=owner)
                owner.peewee_db.create_tables([repository.definitions, repository.runs])
                due = "2025-07-01T09:00:00Z"
                task = ProactiveDefinition("report", "read notes", out_channel_id="null",
                                            schedule={"cadence": "once", "run_at_utc": due})
                manager = ProactiveManager(repository=repository)
                manager.hydrate(task, next_due_at_utc=due, persist=True)
                with installed_services(root, url, "bunshin"):
                    port = BunshinManagerProvider(root, native_model_service=True)
                    assert port.client.health_sync()["manager_pid"] != os.getpid()
                    occurrence, = manager.enqueue_due_triggers()
                    assert occurrence.metadata["scheduled_for"] == due
                    receipts = []

                    async def submit(request):
                        assert request["discard_output"] and not request["delivery_binding"]
                        receipt = await port.start_scheduled_run(request)
                        receipts.append(receipt)
                        if len(receipts) == 1:
                            raise TimeoutError("discarding committed IPC response")
                        return receipt

                    class LostAck:
                        start_scheduled_run = staticmethod(submit)

                    def resolve(channel, target):
                        pytest.fail("silent task requested an external destination")

                    asyncio.run(dispatch_pending_run(repository, LostAck(), resolve))
                    assert repository.latest_run("report").status == "submitting"
                    asyncio.run(dispatch_pending_run(repository, LostAck(), lambda *_: pytest.fail("re-resolved")))
                    run = repository.latest_run("report")
                    assert run.status == "dispatched", (run, receipts)
                    wid = run.trigger_metadata["workflow_id"]
                    assert [row["workflow_id"] for row in receipts] == [wid, wid]
                    status = asyncio.run(port.scheduled_run_status(wid))
                    assert status["workflow"]["workflow_id"] == wid
            finally:
                owner.close()
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("detach", [False, True])
def test_installed_timer_admits_without_a_user_turn(detach):
    from datetime import datetime, timedelta, timezone
    import time

    from pal.foundation import PalV2Database
    from pal.proactive import ProactiveDefinition, ProactiveRepository

    operations = iter(["detach", "attach"])
    requests = []

    def respond(req):
        requests.append(req)
        if len(requests) in (1, 3):
            operation = next(operations)
            return _tool_calls_reply(operation, [(f"c-{operation}", "call_tool", {
                "alias": "manage_plugin", "arguments": {"name": "proactive", "operation": operation},
            })])
        return _text_reply(f"r{len(requests)}", "Checked.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            owner = PalV2Database(root / "pal.sqlite3")
            try:
                repository = ProactiveRepository(owner=owner)
                owner.peewee_db.create_tables([repository.definitions, repository.runs])
                when = datetime.now(timezone.utc) + timedelta(seconds=4)
                due = when.isoformat()
                task = ProactiveDefinition("silent", "read notes", out_channel_id="null",
                                            schedule={"cadence": "once", "run_at_utc": due})
                repository.upsert_definition(task, next_due_at_utc=due)
                with installed_services(root, url, "proactive", "bunshin", management=True):
                    assert repository.run_count() == 0 and datetime.now(timezone.utc) < when
                    if detach:
                        assert "Checked." in str(_send_socket_turn(root / "pal.sock", "Detach."))
                        assert '"attached":false' in str(requests[1]["messages"])
                        time.sleep(max(0, (when - datetime.now(timezone.utc)).total_seconds()) + .4)
                        assert repository.run_count() == 0
                        assert repository.list_definitions()[0].next_due_at_utc == due
                        assert "Checked." in str(_send_socket_turn(root / "pal.sock", "Attach."))
                        assert '"attached":true' in str(requests[3]["messages"])
                    until = time.monotonic() + 8
                    while time.monotonic() < until:
                        run = repository.latest_run("silent")
                        if run and run.trigger_metadata.get("workflow_id"):
                            break
                        time.sleep(.05)
                    assert run and run.trigger_metadata.get("workflow_id"), run
                    assert datetime.now(timezone.utc) >= when
                    assert run.trigger_metadata["scheduled_for"] == due
                    assert run.trigger_metadata["dispatch_request"]["discard_output"] is True
                    assert repository.list_definitions()[0].next_due_at_utc is None
                assert repository.run_count() == 1
            finally:
                owner.close()
    finally:
        server.shutdown()
        server.server_close()


def test_timer_destination_matches_legacy_without_receiving_an_active_turn(tmp_path):
    from pal.plugins_builtin.proactive.native_tools import _destination

    routes = (("chat", "telegram", '{"chat_id":"42"}', "private"),
              ("local", "socket", "{}", "private"))
    cases = [
        ("chat", None), ("chat", {"chat_id": "77", "thread_id": "5"}),
        ("chat", {"thread_id": "5"}), ("local", None),
        ("local", {"session": "selected"}), ("missing", {"chat_id": "77"}),
    ]
    expected = _legacy(tmp_path, """
import json, sys
from types import SimpleNamespace
from pal.channel import ChannelRuntime
routes, cases = json.load(sys.stdin)
channel = ChannelRuntime()
for name, kind, default, _ in routes:
    channel.endpoint_registry.register(SimpleNamespace(
        endpoint=SimpleNamespace(endpoint_id=name, channel_kind=kind),
        derive_default_reply_target=lambda value=default: json.loads(value),
    ))
out = []
for name, target in cases:
    try:
        route = channel.resolve_output_destination(endpoint_id=name, reply_target=target)
        out.append(dict(route, channel_kind=channel.get_endpoint(name).endpoint.channel_kind))
    except ValueError:
        out.append(None)
print(json.dumps(out))
""", [routes, cases])
    for (channel, requested), original in zip(cases, expected, strict=True):
        if original is None:
            with pytest.raises(ValueError):
                _destination(routes, channel, requested)
        else:
            assert _destination(routes, channel, requested) == original
    with pytest.raises(ValueError, match="ambiguous"):
        _destination(routes * 2, "chat", None)


def test_installed_deadline_resolves_private_route_and_rejects_missing_channel():
    import time

    from pal.foundation import PalV2Database
    from pal.proactive import ProactiveDefinition, ProactiveRepository
    from tests.test_native_channel_management import _providers

    requests = []

    def respond(req):
        requests.append(req)
        return _text_reply("offline", "Checked.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            owner = PalV2Database(root / "pal.sqlite3")
            try:
                repository = ProactiveRepository(owner=owner)
                owner.peewee_db.create_tables([repository.definitions, repository.runs])
                due = "2025-07-01T09:00:00Z"
                for name in ("absent", "first"):
                    task = ProactiveDefinition(name, "read notes", out_channel_id=name,
                                                out_reply_target={"peer": "private-target"},
                                                schedule={"cadence": "once", "run_at_utc": due})
                    repository.upsert_definition(task, next_due_at_utc=due)
                with installed_services(root, url, "bunshin", "proactive", channel_fixture=_providers):
                    until = time.monotonic() + 10
                    while time.monotonic() < until:
                        run = repository.latest_run("first")
                        if run and run.trigger_metadata.get("workflow_id"):
                            break
                        time.sleep(.05)
                    assert run and run.trigger_metadata.get("workflow_id"), run
                    assert run.trigger_metadata["dispatch_request"]["delivery_binding"] == {
                        "channel_id": "first", "channel_kind": "fixture_provider",
                        "reply_target": {"peer": "private-target"},
                    }
                    missing = repository.latest_run("absent")
                    assert missing.status == "failed" and "absent" in missing.error_text
                    assert "workflow_id" not in missing.trigger_metadata
                assert "private-target" not in json.dumps(requests)
            finally:
                owner.close()
    finally:
        server.shutdown()
        server.server_close()
