"""Proactive query parity, generation ownership and public socket lifecycle."""
from tests import native_facet_calls as fixture_calls
import json
from pathlib import Path
import sqlite3
import subprocess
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
    return fixture_calls.invoke_tool_facet(str(root), ("turn", "call", alias, tool["canonical"], json.dumps(args), tool["mode"], 0, 0, 1))


def test_proactive_queries_match_independent_python_and_isolate_roots(tmp_path):
    roots = [tmp_path / name for name in ("first", "second")]
    expected = [_mount(root, root.name) for root in roots]
    try:
        for root, baseline in zip(roots, expected, strict=True):
            tools = json.loads(facet.describe_tool_facet(str(root)))["tools"]
            assert {row["alias"] for row in tools} == set(baseline) | {
                "upsert_proactive_task", "manage_proactive_task", "set_proactive_destination", "update_proactive_schedule",
            }
            assert [row["alias"] for row in tools if row["mode"] == "direct"] == ["list_proactive_tasks"]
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
                    port = BunshinManagerProvider(root / "sidecars/bunshin", native_model_service=True)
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
                    owner.close()
                    owner = PalV2Database(root / "sidecars/proactive/pal.sqlite3")
                    repository = ProactiveRepository(owner=owner)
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
            route = _destination(routes, channel, requested)
            assert route["control_scope_key"] == "private"
            assert {key: value for key, value in route.items() if key != "control_scope_key"} == original
    with pytest.raises(ValueError, match="ambiguous"):
        _destination(routes * 2, "chat", None)


def test_destination_preserves_task_scope_and_completes_bound_telegram_target():
    from pal.plugins_builtin.proactive.native_tools import _destination

    canonical = '{"chat_id":"42","message_id":"","thread_id":"","user_id":"42","control_scope_key":"telegram:chat:42:root"}'
    telegram_routes = (("chat", "telegram", canonical, "chat:42:root:42"),)

    promoted = _destination(telegram_routes, "chat", {"chat_id": "42"})
    assert promoted == {
        "channel_id": "chat",
        "channel_kind": "telegram",
        "reply_target": json.loads(canonical),
        "control_scope_key": "chat:42:root:42",
    }
    defaulted = _destination(telegram_routes, "chat", None)
    assert defaulted == promoted

    override = _destination(telegram_routes, "chat", {"chat_id": "77", "thread_id": "5"})
    assert override["reply_target"] == {"chat_id": "77", "thread_id": "5"}
    assert override["control_scope_key"] == "chat:42:root:42"

    for invalid in ({"chat_id": ""}, {"chat_id": "   "}, {"thread_id": ""}, {"user_id": "42"}):
        with pytest.raises(ValueError, match="chat_id"):
            _destination(telegram_routes, "chat", invalid)
    with pytest.raises(ValueError, match="unambiguous destination"):
        _destination(telegram_routes, "chat", {})
    with pytest.raises(ValueError, match="unambiguous destination"):
        _destination((("chat", "telegram", "", "chat:42:root:42"),), "chat", None)

    # Passive sinks and unbound providers have no task control scope.
    passive = _destination((("null", "null", '{"sink":"null"}', ""),), "null", None)
    assert passive == {"channel_id": "null", "channel_kind": "null", "reply_target": {"sink": "null"}}
    unbound = _destination((("first", "fixture_provider", "{}", ""),), "first", {"peer": "private-target"})
    assert unbound == {"channel_id": "first", "channel_kind": "fixture_provider", "reply_target": {"peer": "private-target"}}
    with pytest.raises(ValueError, match="ambiguous"):
        _destination(telegram_routes * 2, "chat", None)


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
                    owner.close()
                    owner = PalV2Database(root / "sidecars/proactive/pal.sqlite3")
                    repository = ProactiveRepository(owner=owner)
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


def test_durable_edits_match_legacy_and_turn_routes_expire(tmp_path):
    operations = [
        ("upsert_proactive_task", {"name": "note", "goal": "first"}),
        ("set_proactive_destination", {"name": "note", "out_channel_name": "other"}),
        ("upsert_proactive_task", {"name": "note", "goal": "changed"}),
        ("update_proactive_schedule", {"name": "note", "schedule": {"cadence": "once", "run_at_utc": "2099-01-02T15:00:00Z"}}),
        ("manage_proactive_task", {"name": "note", "operation": "disable"}),
        ("manage_proactive_task", {"name": "note", "operation": "enable"}),
        ("set_proactive_destination", {"name": "note", "out_reply_target": {}}),
        ("set_proactive_destination", {"name": "note", "out_channel_name": None}),
        ("manage_proactive_task", {"name": "note", "operation": "delete"}),
    ]
    expected = _legacy(tmp_path, """
import json, sys
from types import SimpleNamespace
from pal.channel import ChannelRuntime
from pal.proactive import ProactiveManager, ProactiveIntrospectionProvider
from pal.shared import IntrospectionCall
channel = ChannelRuntime()
for name, chat in (("current", "1"), ("other", "2")):
    channel.endpoint_registry.register(SimpleNamespace(
        endpoint=SimpleNamespace(endpoint_id=name, channel_kind="telegram"),
        derive_default_reply_target=lambda value=chat: {"chat_id": value},
    ))
turn = SimpleNamespace(capture_delivery_binding=lambda _: {
    "channel_id": "current", "channel_kind": "telegram", "reply_target": {"chat_id":"1","thread_id":"7"}})
context = SimpleNamespace(execution_runtime=SimpleNamespace(turn_io=turn), port_registry={"channel:channel":channel})
provider = ProactiveIntrospectionProvider(ProactiveManager(), context=context)
handlers = {"upsert_proactive_task": provider.create, "set_proactive_destination": provider.set_destination,
            "update_proactive_schedule": provider.update_schedule, "manage_proactive_task": provider.manage_task}
print(json.dumps([handlers[name](IntrospectionCall(name=name, args=args, meta={"turn_id":"turn"})).structured
                  for name,args in json.load(sys.stdin)]))
""", operations)
    root = tmp_path / "mounted"
    _mount(root, "original")
    try:
        assert facet.lifecycle_tool_facet(str(root), 1, "turn", "current", "telegram",
            '{"chat_id":"1","thread_id":"7"}', "private-scope", (("other", "telegram", '{"chat_id":"2"}', "other-scope"),)) == 0
        for (alias, args), original in zip(operations, expected, strict=True):
            reply = _invoke(root, alias, args)
            assert reply[:3] == (True, True, "ok"), reply
            assert json.loads(reply[4]) == original
            assert "chat_id" not in reply[3] and "thread_id" not in reply[3]
        assert facet.lifecycle_tool_facet(str(root), 4, "turn") == 0
        failed = _invoke(root, "upsert_proactive_task", {"name": "late", "goal": "no stale delivery"})
        assert not failed[1], failed
        with sqlite3.connect(root / "pal.sqlite3") as db:
            assert db.execute("SELECT proactive_id FROM proactive_definitions").fetchall() == [("original",)]
    finally:
        assert facet.close_tool_facet(str(root)) == 0


def _role_schema(root, conn):
    # The small socket fixture omits audit columns read by the Manager.
    for column in ("created_at", "updated_at"):
        conn.execute(f"ALTER TABLE llm_endpoints ADD COLUMN {column} TEXT DEFAULT '2025-01-01T00:00:00+00:00'")


@pytest.mark.parametrize("restart", [None, "inflight", "startup_failure"])
def test_installed_write_wakes_idle_deadline_and_retains_frozen_surface(restart):
    from contextlib import ExitStack, closing
    from datetime import datetime, timedelta, timezone
    import signal
    import threading
    import time

    from pal.bunshin.ipc import BunshinManagerClient
    from pal.foundation import PalV2Database
    from pal.foundation.background_inbox import BackgroundInbox
    from pal.proactive import ProactiveRepository
    from pal.skill.models import SkillModel

    held = threading.Event()
    release = threading.Event()
    requests = []
    during_work = []

    def respond(req):
        if held.is_set() and not release.is_set():
            during_work.append(req)
            if len(during_work) == 1:
                return _tool_calls_reply("replace", [("hot", "call_tool", {
                    "alias": "manage_plugin", "arguments": {"name": "bunshin", "operation": "reload"},
                })])
            return _text_reply("busy", "Checked.")
        requests.append(req)
        if len(requests) == 1:
            return _tool_calls_reply("create", [("create", "call_tool", {"alias": "upsert_proactive_task",
                "arguments": {"name": "timer", "goal": "read notes from conversation-history" if restart is None else "read notes",
                              "out_channel_name": "null"}})])
        if len(requests) == 2:
            due = (datetime.now(timezone.utc) + timedelta(seconds=2)).isoformat()
            return _tool_calls_reply("update", [("update", "call_tool", {"alias": "update_proactive_schedule",
                "arguments": {"name": "timer", "schedule": {"cadence": "once", "run_at_utc": due}}})])
        if len(requests) == 4:
            if restart == "inflight":
                held.set()
                assert release.wait(25)
            return _tool_calls_reply("done", [("candidate", "submit_candidate", {"result_text": "Notes checked."})])
        return _text_reply(f"r{len(requests)}", "Checked.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            owner = PalV2Database(root / "pal.sqlite3")
            try:
                repo = ProactiveRepository(owner=owner)
                owner.peewee_db.create_tables([repo.definitions, repo.runs])
                with ExitStack() as stack:
                    from pal.plugins.layout import roster
                    plan = roster({"proactive": {}, "bunshin": {}}, management=True)
                    plan["role_models"] = {"endpoints": ["fixture-offline"], "environment": ["PAL_SYNTHETIC_HOST_KEY"]}
                    proc = stack.enter_context(installed_services(
                        root, url, "proactive", "bunshin", management=True, channel_fixture=_role_schema,
                        host_plan=plan, passive_plugins=("null_channel",),
                    ))
                    if restart is None:
                        archive = root / "data/conversation-history/2026-01-01.jsonl"
                        archive.write_bytes(b'{"text":"fixture"}\n{"incomplete":')
                        archive.with_name("outside.jsonl").symlink_to(root / "pal.sqlite3")
                    owner.close()
                    owner = PalV2Database(root / "sidecars/proactive/pal.sqlite3")
                    repo = ProactiveRepository(owner=owner)
                    if restart == "startup_failure":
                        # Fail the private reader, which no longer borrows the host database.
                        with closing(sqlite3.connect(root / "sidecars/bunshin/pal.sqlite3")) as state:
                            state.execute(f'DROP TABLE "{SkillModel._meta.table_name}"')
                    frames = _send_socket_turn(root / "pal.sock", "Schedule a silent task.")
                    assert "Checked." in str(frames), frames
                    assert len(requests) == 3, requests
                    assert all(req["tools"] == requests[0]["tools"] for req in requests)
                    assert len(repo.list_definitions()) == 1, _message_texts(requests[1])
                    task, = repo.list_definitions()
                    assert task.definition.out_channel_id == "null" and task.next_due_at_utc, _message_texts(requests[2])
                    if restart == "startup_failure":
                        # The Manager admits the workflow but the role cannot mount
                        # its reader. Stop during backoff, then repair and recover.
                        until = time.monotonic() + 15
                        with closing(sqlite3.connect(root / "sidecars/bunshin/data/bunshin/bunshin.sqlite3")) as db:
                            while not (failed := db.execute(
                                "SELECT error_text FROM bunshin_role_attempts WHERE error_kind='worker_process_failed'"
                            ).fetchone()):
                                assert time.monotonic() < until
                                time.sleep(.05)
                        assert "native_tool_facet_open" in failed[0]
                        assert len(requests) == 3
                        original = repo.latest_run("timer")
                    if restart == "inflight":
                        client = BunshinManagerClient(root / "sidecars/bunshin", request_timeout_seconds=2)
                        try:
                            assert held.wait(15)
                            original = repo.latest_run("timer")
                            pid = client.health_sync()["manager_pid"]
                            frames = _send_socket_turn(root / "pal.sock", "Try reloading.", "reload")
                            assert "Checked." in str(frames), frames
                            assert len(during_work) == 2
                            message = _message_texts(during_work[-1])
                            assert '"logical_unload_committed":false' in message and '"attached":true' in message, message[-800:]
                            assert client.health_sync()["manager_pid"] == pid
                            proc.send_signal(signal.SIGINT)
                            until = time.monotonic() + 5
                            while not (health := client.health_sync())["draining"]:
                                assert time.monotonic() < until, health
                                time.sleep(.02)
                            assert health["active_count"] == 1
                            # The normal plugin kill timer is 4 s. A role that is actively
                            # producing a durable receipt must retain its shutdown lease.
                            with pytest.raises(subprocess.TimeoutExpired):
                                proc.wait(timeout=4.5)
                            assert client.health_sync()["manager_pid"] == pid
                        finally:
                            release.set()
                        assert proc.wait(timeout=15) == 0
                    if restart:
                        stack.close()
                        # Bootstrapping the private owner repairs its missing reader table.
                        assert not (root / "sidecars/bunshin/data/bunshin/manager.sock").exists()
                        assert not (root / "sidecars/bunshin/data/bunshin-role/role.sock").exists()
                        stack.enter_context(installed_services(root, url, restart=True))
                    until = time.monotonic() + 20
                    while time.monotonic() < until:
                        run = repo.latest_run("timer")
                        if run and run.status in {"completed", "failed", "cancelled", "rejected"}:
                            break
                        time.sleep(.05)
                    assert run and run.trigger_metadata.get("workflow_id"), run
                    assert run.trigger_metadata["dispatch_request"]["discard_output"] is True
                    assert run.status == "completed" and run.completed_at and not run.error_text, run
                    if restart:
                        assert run.proactive_run_id == original.proactive_run_id
                        assert run.trigger_metadata["workflow_id"] == original.trigger_metadata["workflow_id"]
                    assert run.output_summary == "Notes checked."
                    if restart is None:
                        snapshot = (root / "sidecars/bunshin/data/bunshin/scheduled-inputs"
                                    / run.trigger_metadata["workflow_id"] / "conversation-history")
                        assert [path.name for path in snapshot.iterdir()] == [archive.name]
                        assert (snapshot / archive.name).read_bytes() == b'{"text":"fixture"}\n'
                    assert len(requests) == 5
                    assert "submit_candidate" in {tool["function"]["name"] for tool in requests[3]["tools"]}
                    assert "submit_candidate" not in {tool["function"]["name"] for tool in requests[0]["tools"]}
                    assert repo.run_count() == 1
                    inbox = BackgroundInbox(root)
                    handoff, = inbox.pending()
                    assert handoff["delivery_status"] == "discarded"
                    assert handoff["result_text"] == run.output_summary
                    assert handoff["workflow_id"] == run.trigger_metadata["workflow_id"]
                    for index in (1, 2):
                        frames = _send_socket_turn(root / "pal.sock", "Any news?", f"next-{index}")
                        assert frames[-1]["type"] == "llm_done"
                        assert not inbox.pending()
                        assert len(requests) == 5 + index
                        assert _message_texts(requests[-1]).count(json.dumps(handoff, ensure_ascii=False)) == 1
            finally:
                owner.close()
    finally:
        server.shutdown()
        server.server_close()


def test_edit_failure_cannot_publish_or_retain_private_routes(tmp_path):
    root = tmp_path / "mounted"
    _mount(root, "original")
    try:
        with sqlite3.connect(root / "pal.sqlite3") as db:
            db.execute("""CREATE TRIGGER fail_update BEFORE UPDATE ON proactive_definitions
                          BEGIN SELECT RAISE(ABORT, 'fixture refusal'); END""")
            private = {"chat_id": "private-999", "thread_id": 44}
            run_data = {"background_protocol": 1, "definition": {"out_reply_target": private},
                        "dispatch_request": {"delivery_binding": {"reply_target": private}}}
            db.execute("UPDATE proactive_runs SET trigger_metadata=?", (json.dumps(run_data),))
        reply = _invoke(root, "manage_proactive_task", {"name": "original", "operation": "disable"})
        assert reply == ("handler_error", "builtin:proactive", "fixture refusal")
        for alias in ("read_proactive_task", "list_proactive_runs"):
            result = _invoke(root, alias, {"name": "original"})
            assert result[1] and "private-999" in result[4] and "private-999" not in result[3]
            if alias == "read_proactive_task":
                assert json.loads(result[4])["enabled"] is True
        with sqlite3.connect(root / "pal.sqlite3") as db:
            assert db.execute("SELECT enabled FROM proactive_definitions").fetchone() == (1,)
    finally:
        assert facet.close_tool_facet(str(root)) == 0


def test_installed_implicit_destination_is_private_without_a_manager():
    requests = []

    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            return _tool_calls_reply("create", [("create", "call_tool", {"alias": "upsert_proactive_task",
                "arguments": {"name": "personal", "goal": "read notes"}})])
        if len(requests) == 2:
            return _tool_calls_reply("read", [("read", "call_tool", {"alias": "read_proactive_task",
                "arguments": {"name": "personal"}})])
        return _text_reply("end", "Checked.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            _legacy(root, ORACLE, "preserved")
            with installed_services(root, url, "proactive"):
                frames = _send_socket_turn(root / "pal.sock", "Create a task", "private-origin-654")
                assert "Checked." in str(frames), frames
            assert len(requests) == 3
            with sqlite3.connect(root / "sidecars/proactive/pal.sqlite3") as db:
                row = db.execute("SELECT out_channel_id,out_reply_target_blob FROM proactive_definitions "
                                 "WHERE proactive_id='personal'").fetchone()
                assert row and row[0] == "fixture-socket" and json.loads(row[1]), row
            assert "private-origin-654" not in json.dumps(requests)
            assert all("out_reply_target" not in _message_texts({"messages": [
                message for message in req["messages"] if message.get("tool_call_id")
            ]}) for req in requests[1:])
    finally:
        server.shutdown()
        server.server_close()


def test_passive_destination_cannot_supply_a_workflow_control_binding(tmp_path, monkeypatch):
    from pal.plugins_builtin.bunshin import native_tools
    from pal.plugins.settings import PluginSettings

    readers = []
    def register(add, root, policy, capture):
        readers.append(capture)
        add(facet.FacetToolDescriptor("query", "op_query", "query", {}, is_parallel_safe=False, mode="indirect"), lambda *_: None)
        return facet.FacetToolSession(events=facet.FacetTaskEvents(42, lambda: 0, lambda *_: 1))

    monkeypatch.setattr(native_tools, "register_owned_native_tools", register)
    _legacy(tmp_path, ORACLE, "original")
    PluginSettings(tmp_path).set("plugin.enabled:proactive", True)
    (tmp_path / "config").mkdir(exist_ok=True)
    (tmp_path / "config/native_tool_providers.json").write_text(
        json.dumps({"modules": [native_tools.__name__, MODULE]}))
    root = str(tmp_path)
    candidates = (("bunshin", "0.1.0", True, (), True), *CANDIDATES)
    assert facet.open_installed_tool_facet(root, native_tools.__name__, candidates) == 0
    try:
        assert facet.lifecycle_tool_facet(root, 1, "turn", "socket", "socket", '{"session":"1"}',
            "socket-a", (("null", "null", '{"sink":"null"}', ""),)) == 0
        with pytest.raises(ValueError, match="no admitted"):
            readers[0]("turn", "null")
        reply = _invoke(tmp_path, "set_proactive_destination", {"name": "original", "out_channel_name": "null"})
        assert reply[1] and json.loads(reply[4])["out_reply_target"] == {"sink": "null"}
        assert facet.lifecycle_tool_facet(root, 4, "turn") == 0
    finally:
        assert facet.close_tool_facet(root) == 0


def _reminder_consumer(folder):
    """Test only the deadline port. This fixture supplies no Dreaming runtime."""
    from tests.test_native_plugin_management import _install_dependency_fixture

    _install_dependency_fixture(folder, (("notice", []),))
    package = folder / "notice"
    manifest = package / "plugin.toml"
    manifest.write_text(manifest.read_text() + '\n[native_tools]\nregistration = "service.v1"\n')
    (package / "native_tools.py").write_text('''from contextlib import nullcontext
from pal.execution.native_tool_facet import FacetDeadline, FacetToolDescriptor, FacetToolSession
from pal.memory.dreaming.failure_reminders import reconcile_failure_reminders
from pal.memory.storage import MemoryStorage
from pal.shared.proactive_protocol import SILENT_ONCE_SCHEDULER


PAL_TOOL_FACET_API = 3

def register_service_native_tools(add, root, policy):
    add(FacetToolDescriptor("read_notice", "op_read_notice", "Read notice", {"type": "object"},
                            is_parallel_safe=False, mode="indirect", domain="system", module_id="notice"), lambda *_: (True, "notice"))

    async def reconcile(port, routes):
        reconcile_failure_reminders(MemoryStorage(root), port, service_ready=True)
        return 0

    return FacetToolSession(search_records={"read_notice": {"domain": "system", "purpose": "Read notice"}},
                            deadline=FacetDeadline(SILENT_ONCE_SCHEDULER, reconcile, nullcontext))
''')


def test_installed_deadline_chains_silent_receipt_before_workflow_wake():
    import time
    from pal.foundation import PalV2Database
    from pal.memory.storage import MemoryStorage
    from pal.proactive import ProactiveRepository
    from pal.skill.models import SkillModel

    requests = []

    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            line, = [line for line in _message_texts(req).splitlines() if line.startswith("- reference:task:")]
            args, _ = json.JSONDecoder().raw_decode(line.split("read_file_args=", 1)[1])
            return _tool_calls_reply("read", [("read-task", "read_file", args)])
        if len(requests) == 2:
            return _tool_calls_reply("notice", [("submit", "submit_candidate", {"result_text": "Pending notice."})])
        return _text_reply("done", "Checked.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            storage = MemoryStorage(root)
            storage.create_initial()
            pending = json.dumps({"failed_at": "yesterday", "failure_log": "private.json", "error": "offline review",
                                  "failure_reminder": {"scheduled": False}})
            with storage.connection(write=True) as db:
                db.execute("INSERT INTO dreaming_runs(run_id,status,report_json,created_at,updated_at) "
                           "VALUES ('demo','failed',?,'then','then')", (pending,))
            owner = PalV2Database(root / "pal.sqlite3")
            try:
                repo = ProactiveRepository(owner=owner)
                owner.peewee_db.create_tables([repo.definitions, repo.runs])
                with owner.peewee_db.bind_ctx([SkillModel]):
                    owner.peewee_db.create_tables([SkillModel])
                name = "memory-dreaming-failure-demo"
                with installed_services(root, url, "proactive", "bunshin", "dreaming", memory=True, channel_fixture=_role_schema, role_models=True,
                                        public_cli=True, passive_plugins=("null_channel",)):
                    owner.close()
                    owner = PalV2Database(root / "sidecars/proactive/pal.sqlite3")
                    repo = ProactiveRepository(owner=owner)
                    until = time.monotonic() + 20
                    while not (run := repo.latest_run(name)) or run.status != "completed":
                        assert time.monotonic() < until, run
                        time.sleep(.05)
                    assert run.output_summary == "Pending notice."
                    assert "offline review" in _message_texts(requests[1])
                    assert repo.run_count() == 1
                # Crash window between committing the task and recording its ACK.
                with storage.connection(write=True) as db:
                    db.execute("UPDATE dreaming_runs SET report_json=?", (pending,))
                with installed_services(root, url, restart=True, public_cli=True):
                    until = time.monotonic() + 5
                    while True:
                        with storage.connection() as db:
                            report = json.loads(db.execute("SELECT report_json FROM dreaming_runs").fetchone()[0])
                        if report["failure_reminder"]["scheduled"]:
                            break
                        assert time.monotonic() < until, report
                        time.sleep(.05)
                    assert report["failure_reminder"]["proactive_id"] == name
                    task, = repo.list_definitions()
                    assert task.next_due_at_utc is None
                    assert repo.run_count() == 1
                    assert len(requests) == 3
            finally:
                owner.close()
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("interrupt", [None, "SIGINT", "SIGTERM"])
def test_invalid_tool_rolls_back_its_attachment_while_manager_survives(interrupt):
    def broken(folder):
        from tests.native_service_fixture import render_probe
        from tests.test_native_plugin_management import _install_dependency_fixture
        _install_dependency_fixture(folder, (("notice", ["bunshin"]),))
        # Build a valid static contract first. Only the runtime attachment is faulty.
        render_probe(folder.parents[2], "notice")
        module = folder / "notice/native_tools.py"
        source = module.read_text().replace('search_records={', 'search_records={} if True else {')
        if interrupt:
            # Signal only the test provider process during attachment.
            source = source.replace("    return FacetToolSession(",
                                    f"    import signal\n    signal.raise_signal(signal.{interrupt})\n    return FacetToolSession(")
        module.write_text(source)

    with tempfile.TemporaryDirectory(dir="/tmp") as directory:
        root = Path(directory)
        diagnostics = []
        with installed_services(root, "http://127.0.0.1:1", "bunshin", "notice", package_fixture=broken,
                                diagnostics=diagnostics) as process:
            assert process.poll() is None
            assert (root / "sidecars/bunshin/data/bunshin/manager.sock").is_socket()
            assert _send_socket_turn(root / "pal.sock", "/status", "recovery-control")
        diagnostic, = diagnostics
        assert "plugin notice initial fault:" in diagnostic and "plugin notice fault phase=" in diagnostic, diagnostic
        assert "plugin notice initial registered" not in diagnostic
        assert "plugin bunshin initial registered" in diagnostic
        if interrupt is None:
            assert "tool has no search rank record: read_notice" in diagnostic
        assert (root / "sidecars/bunshin/data/bunshin/bunshin.sqlite3").exists()
        assert not (root / "sidecars/bunshin/data/bunshin/manager.sock").exists()
        assert not (root / "sidecars/bunshin/data/bunshin-role/role.sock").exists()


@pytest.mark.parametrize("case", ["foreign_owner", "wrong_contract", "cycle", "detach"])
def test_deadline_binding_is_typed_and_generation_scoped(tmp_path, monkeypatch, case):
    from contextlib import nullcontext
    from pal.plugins_builtin.lsp import native_tools as first
    from pal.plugins_builtin.mcp import native_tools as second
    from pal.shared.ports import PortKey
    from pal.shared.proactive_protocol import SilentOnceSchedulerPort

    source = PortKey("lsp:demo", SilentOnceSchedulerPort)
    sink = PortKey("mcp:demo", SilentOnceSchedulerPort)
    seen = []

    class Port:
        def ensure_silent_once(self, *, proactive_id, goal, method):
            return proactive_id

    port = Port()

    async def wake(supplier, routes):
        seen.append(supplier)
        return 42

    def mount(name, offered, required):
        def register(add, root, policy):
            add(facet.FacetToolDescriptor(name, "op_" + name, name, {}, is_parallel_safe=False, mode="indirect"), lambda *_: None)
            return facet.FacetToolSession(
                close=lambda: seen.append(name),
                deadline_port=(offered, port),
                deadline=facet.FacetDeadline(required, wake, nullcontext) if required else None,
            )
        return register

    monkeypatch.setattr(first, "register_service_native_tools",
                        mount("left", sink if case == "foreign_owner" else source, sink if case == "cycle" else None))
    monkeypatch.setattr(second, "register_service_native_tools",
                        mount("right", sink, PortKey(source.name, object) if case == "wrong_contract" else source))
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": [first.__name__, second.__name__]}))
    root = str(tmp_path)
    status = facet.open_installed_tool_facet(root, "", (("lsp", "0.1.0"), ("mcp", "0.1.0")))
    if case != "detach":
        assert status == 1
        assert seen == (["left"] if case == "foreign_owner" else ["right", "left"])
        return
    assert status == 0
    try:
        assert json.loads(facet.describe_tool_facet(root))["service_deadline"]
        detached = json.loads(fixture_calls.stage_tool_generation(root, 1, 2, first.__name__, False))
        assert detached["ok"] and "service_deadline" not in detached
        assert fixture_calls.invoke_service_deadline(root, 2, ()) == 0 and not seen
        assert fixture_calls.invoke_service_deadline(root, 1, ()) == 42 and seen == [port]
        assert fixture_calls.release_tool_generation(root, 1) == 0
        assert seen == [port, "left"]
    finally:
        assert facet.close_tool_facet(root) == 0
    assert seen == [port, "left", "right"]
