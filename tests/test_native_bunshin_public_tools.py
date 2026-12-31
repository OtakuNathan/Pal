"""Public resident -> indirect Bunshin queries -> separately owned installed Manager."""
from __future__ import annotations

from tests import native_facet_calls as fixture_calls
from tests.native_service_fixture import wait_for_initial_devices
import json
import os
from pathlib import Path
import select
import shutil
import signal
import socket
import time
import sqlite3
import subprocess
import sys
import tempfile

import pytest

from pal.execution import native_tool_facet as facet
from pal.plugins.settings import PluginSettings
from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync
from tests.isolated_demo.developer.test_native_active_tools import (
    _message_texts, _read_ready_event, _send_socket_turn, _start_model_server,
    _text_reply, _tool_calls_reply,
)
from tests.isolated_demo.developer.test_native_bundle_deployment import _seed


def _declare(root):
    (root / "config").mkdir(exist_ok=True)
    (root / "config/native_tool_providers.json").write_text(
        json.dumps({"modules": ["pal.plugins_builtin.bunshin.native_tools"]})
    )


@pytest.mark.parametrize("case", ["disabled", "role", "removed", "incompatible", "old_queries", "missing"])
def test_public_discovery_cannot_start_a_manager(tmp_path, monkeypatch, case):
    from pal.bunshin.ipc import BunshinManagerClient

    _declare(tmp_path)
    PluginSettings(tmp_path).set("plugin.enabled:bunshin", case != "disabled")
    if case == "role":
        (tmp_path / "role_pack.json").write_text("{}")
    if case == "removed":
        (tmp_path / "packages/records").mkdir(parents=True)
        (tmp_path / "packages/records/plugin-bunshin.json").write_text('{"status":"uninstalling"}')
    probes = []

    def health(self):
        probes.append(self.runtime_root)
        if case == "missing":
            raise FileNotFoundError()
        return {"ok": True, "health_source": "bunshin_manager", "lifecycle_protocol": "plugin_raii.v1",
                "native_memory_checks": case == "old_queries", "llm_model_service": "native_role_v1"}

    monkeypatch.setattr(BunshinManagerClient, "health_sync", health)
    assert facet.open_tool_facet(str(tmp_path)) == 1
    assert probes == ([tmp_path] if case in {"incompatible", "old_queries", "missing"} else [])
    assert not (tmp_path / "data").exists()
    assert not json.loads(facet.describe_tool_facet(str(tmp_path)))["ok"]


_OWNER = """
from pathlib import Path
import sys
from pal.bunshin.capabilities import BunshinManagerProvider
from pal.bunshin.service import BunshinWorkflowService
root = Path(sys.argv[1])
owner = BunshinManagerProvider(root, native_model_service=True)
try:
    health = owner.attach_manager()
    # The old manager remains an independent foreign owner on the original root.
    # The new attachment is the only owner allowed to start on its private store.
    state = root / "sidecars/bunshin"
    state.parent.mkdir(mode=0o700)
    state.mkdir(mode=0o700)
    service = BunshinWorkflowService(state)
    for actor, title in (("pal", "Quartz"), ("other", "PrivateTask")):
        service.create_task(dict(title=title, objective="Observe weather", profile="software_engineering.v2_coder",
                                 workspace={"kind":"new_project","project_name":title}, actor=actor, source_channel="local"))
    print(Path(sys.modules["pal"].__file__).parents[1], flush=True)
    sys.stdin.readline()
    assert owner.client.health_sync()["manager_pid"] == health["manager_pid"]
finally:
    owner.detach_manager()
"""


def test_installed_resident_scopes_bunshin_queries_without_replacing_foreign_manager():
    location = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not location:
        pytest.skip("requires an isolated installation")
    prefix = Path(location).absolute()
    python = prefix / "bin/python"
    env = dict(os.environ, PAL_SYNTHETIC_HOST_KEY="private-fixture-key", NO_PROXY="127.0.0.1,localhost")
    for name in ("PYTHONPATH", "PYTHONHOME", "PAL_NATIVE_LIVE_DIR", "PAL_NATIVE_MODEL_BUILD"):
        env.pop(name, None)
    calls = [
        ("read_bunshin_catalog", {"kind": "families"}),
        ("search_bunshin_tasks", {}),
        ("read_bunshin_task_status", {"task": "Quartz"}),
        ("read_bunshin_task_result", {"task": "Quartz"}),
    ]
    requests = []

    def respond(req):
        index = len(requests)
        requests.append(req)
        if index >= len(calls):
            return _text_reply("final", "Queries complete.")
        alias, args = calls[index]
        return _tool_calls_reply(f"round-{index}", [(f"query-{index}", "call_tool", {"alias": alias, "arguments": args})])

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            db = _seed(root, url)
            with sqlite3.connect(db) as conn:
                conn.execute("UPDATE llm_endpoints SET context_window=65536")
                conn.execute("DELETE FROM channel_endpoints")
                conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                             ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                              "{}", "{}", "created", "original", None))
            _declare(root)
            (root / "config/native_tool_providers.json").write_text(json.dumps({
                "protocol": "pal.sidecar.v1", "providers": {"bunshin": {}},
            }))
            target = root / "plugins/_builtin/bunshin"
            target.mkdir(parents=True)
            shutil.copyfile(Path(__file__).resolve().parents[1] / "python/pal/plugins_builtin/bunshin/plugin.toml", target / "plugin.toml")
            owner = subprocess.Popen([python, "-I", "-c", _OWNER, root], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, env=env, text=True, cwd=root)
            try:
                assert select.select([owner.stdout], [], [], 30)[0]
                site = Path(owner.stdout.readline().strip())
                assert site.is_relative_to(prefix)
                cmd = [prefix / "bin/pal-native", "dialogue-configured-socket", "--runtime-root", root,
                       "--installed-language-python", python, "--installed-language-path", site, "--enable-tools"]
                log = tempfile.TemporaryFile()
                proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=log, text=True, env=env, cwd=root)
                try:
                    _read_ready_event(proc, timeout=20)
                    wait_for_initial_devices(proc, log, 20)
                    assert (root / "sidecars/bunshin/data/bunshin/manager.sock").is_socket()
                    frames = _send_socket_turn(root / "pal.sock", "Check my background task.")
                    assert "Queries complete." in "".join(f.get("text") or "" for f in frames), frames
                finally:
                    proc.send_signal(signal.SIGINT)
                    out, _ = proc.communicate(timeout=25)
                    log.seek(0)
                    err = log.read().decode()
                    log.close()
                assert proc.returncode == 0, (out, err)
            finally:
                owner.communicate(input="done\n", timeout=30)
                assert owner.returncode == 0
            assert not (root / "data/bunshin/manager.sock").exists()
    finally:
        server.shutdown()
        server.server_close()
    assert len(requests) == 5
    for req in requests:
        assert [tool["function"]["name"] for tool in req["tools"]] == [
            "call_tool", "man_tool", "read_result_snapshot", "search_tools", "start_bunshin_workflow"]
        assert "PrivateTask" not in _message_texts(req)
    for req, title in zip(requests[1:], ("Bunshin catalog:", "Bunshin task search:", "bunshin task status:",
                                        "background task is not terminal:"), strict=True):
        text = _message_texts(req)
        assert title in text, text[-900:]
    assert '"title":"Quartz"' in _message_texts(requests[2])
    assert '"state":"ACTIVE"' in _message_texts(requests[3])


def test_exclusive_manager_registration_preserves_foreign_owner(tmp_path, monkeypatch):
    from pal.bunshin.capabilities import BunshinManagerProvider
    from pal.bunshin.ipc import BunshinManagerClient

    monkeypatch.setattr(BunshinManagerClient, "health_sync", lambda self: {
        "ok": True, "health_source": "bunshin_manager", "lifecycle_protocol": "plugin_raii.v1",
        "native_memory_checks": True, "llm_model_service": "native_role_v1", "manager_pid": 9001,
        "workflow_query_protocol": "pal.bunshin.queries.v1",
    })
    monkeypatch.setattr(BunshinManagerClient, "shutdown_sync", lambda *a, **kw: pytest.fail("foreign shutdown"))
    provider = BunshinManagerProvider(tmp_path, native_model_service=True, exclusive_attachment=True)
    with pytest.raises(RuntimeError, match="already owned"):
        provider.attach_manager()
    provider.detach_manager()
    assert provider.process is None


def _prepare_product(root, *, file=False):
    from pal.bunshin.contracts import AggregateType
    from pal.bunshin.service import BunshinWorkflowService
    from pal.bunshin.workspace_git import _git
    from tests.test_bunshin_background_engine import commit

    service = BunshinWorkflowService(root)
    workflow_id, = service.repository.queries.workflow_ids()
    deadline = time.monotonic() + 15
    while True:
        nodes = service.repository.queries.list_workflow_snapshots(workflow_id)
        waiting = [n for n in nodes if n.aggregate_type == AggregateType.DAG_NODE_RUN and n.state == "WAITING_PRODUCT"]
        if waiting:
            break
        assert time.monotonic() < deadline, [(n.aggregate_type, n.state) for n in nodes]
        time.sleep(0.05)
    node, = waiting
    clone = root / "external-note"
    _git(root, "clone", str(root / "data/bunshin/general/research"), str(clone))
    candidate = commit(clone, "note.md", "private working note")
    return service, workflow_id, {
        "workflow_id": workflow_id, "node_run_id": node.aggregate_id,
        "generation": node.payload["graph_generation"], "submission_id": "external-1",
        "repository": str(clone), "commit_sha": candidate, "result_text": "Observation complete",
        "deliverable_paths": ["note.md"] if file else [],
    }


def _submit_product(root, client, *, file=False):
    service, workflow_id, product = _prepare_product(root, file=file)
    client.request_sync("submit_external_product", product)
    return service, workflow_id


def _verify_primary(service, workflow_id, request_id=None, *, lost=False, file=False):
    store = service.repository.deliveries
    task_id = service.resolve_task_selector(selector="research", actor="pal")
    deadline = time.monotonic() + 10
    while True:
        row = store.latest_task_delivery(task_id=task_id, workflow_id=workflow_id, event_kind="workflow_terminal")
        if row and row["status"] == ("uncertain" if lost else "delivered"):
            if request_id is not None:
                assert request_id == "task-notification:" + row["delivery_id"]
            expected = ("attachment:0",) if file else ()
            assert store.delivered_task_delivery_parts(row["delivery_id"]) == expected + (() if lost else ("primary",))
            break
        assert time.monotonic() < deadline, row and row["status"]
        time.sleep(0.05)


def _replay_task_question(root, client, peer, stream, *, before_click=None, edited=None):
    from pal.bunshin.role_gateway import RoleAssignmentGateway
    from pal.bunshin.service import BunshinWorkflowService
    from dataclasses import replace
    from tests.test_bunshin_checkpoint_lifecycle import launch, write_initial, write_parked
    from tests.test_bunshin_role_protocol import BunshinRoleProtocolTests

    service = BunshinWorkflowService(root)
    task_id = service.resolve_task_selector(selector="research", actor="pal")
    binding = service.repository.delivery_bindings.read_task_delivery(task_id)["current"]
    role = BunshinRoleProtocolTests()
    role.initialize_role(root)
    repo = role.repository
    with repo.database.write_connection() as db:
        db.execute("UPDATE bunshin_aggregate_snapshots SET payload_json = json_set(payload_json,"
                   "'$.task_id',?,'$.owner','pal') WHERE aggregate_type='workflow' AND aggregate_id='workflow-router'", (task_id,))
    # The test owns this simulated worker. A production effect lets the live Manager
    # recover its queued assignment before the fixture claims the lease.
    request = replace(role.request(), execution_spec={"effect_type": "fixture_question"})
    _, attempt, fence, token = launch(role, request=request)
    output, _ = write_initial(role, attempt, fence)
    wait_id = "clarification_private"
    write_parked(role, output, fence, wait_id, kind="clarification")
    row = RoleAssignmentGateway(service).call("interaction_park", {
        "access_token": token, "kind": "clarification", "wait_id": wait_id, "sequence": 1,
        "request": {"questions": [{"id": "scope", "question": "Which routes?", "options": [{"label": "Public"}]}]},
    })["delivery"]
    assert repo.deliveries.acknowledge_task_delivery(row["delivery_id"])
    if peer is None:
        binding["reply_target"]["message_id"] = "12"
    else:
        binding["reply_target"]["request_id"] = "req-rebound"
    assert client.request_sync("rebind_task_delivery", {"task_id": task_id, "binding": binding})["changed"]
    if peer is None:
        deadline = time.monotonic() + 10
        while True:
            resolved = repo.deliveries.latest_task_delivery(task_id=task_id, workflow_id="workflow-router",
                                                            event_kind="clarification_resolved")
            if resolved and resolved["status"] == "delivered":
                break
            assert time.monotonic() < deadline, (resolved, repo.interaction_waits.get(wait_id)["state"])
            time.sleep(.05)
        assert repo.interaction_waits.get(wait_id)["answer"]["clarification"]["answers"] == [
            {"question_id": "scope", "answer": "Public"}]
        return
    frame = read_sidecar_message_sync(stream)
    assert frame["type"] == "interactive_open" and wait_id not in json.dumps(frame), frame
    card = frame["interaction"]
    assert card["interaction_kind"] == "bunshin_clarification"
    click = dict(type="interaction_result", interaction_id=card["interaction_id"],
                 button_token=card["buttons"][0][0]["token"])
    if edited is not None:
        field = card["inputs"][0]
        click.update(button_token=field["submit"]["token"], input_values={field["input_id"]: edited})
    if before_click:
        before_click()
    peer.sendall(pack_sidecar_message(dict(click, request_id="choose")))
    frames = []
    while not {"interactive_resolve", "done"}.issubset({f["type"] for f in frames}):
        frames.append(read_sidecar_message_sync(stream))
        assert frames[-1]["type"] != "error", frames
    assert any(f.get("interaction", {}).get("interaction_id") == card["interaction_id"] for f in frames)
    assert repo.interaction_waits.get(wait_id)["answer"]["clarification"]["answers"] == [
        {"question_id": "scope", "answer": edited or "Public"}]
    peer.sendall(pack_sidecar_message(dict(click, request_id="duplicate")))
    assert read_sidecar_message_sync(stream)["type"] == "error"
    if before_click:
        # The client acknowledgement may overtake the Manager's durable
        # delivery receipt. Switching during that interval must stay busy.
        deadline = time.monotonic() + 10
        while True:
            resolved = repo.deliveries.latest_task_delivery(task_id=task_id, workflow_id="workflow-router",
                                                             event_kind="clarification_resolved")
            health = client.health_sync()
            if resolved and resolved["status"] == "delivered" and all(
                health[key] == 0 for key in ("active_count", "background_count", "materialized_role_count", "inherited_role_count")
            ):
                break
            assert time.monotonic() < deadline, (resolved, health)
            time.sleep(.02)


@pytest.mark.parametrize("edited", [None, "Option: Public\nUser changes: only after approval"])
def test_reload_rebinds_notifications_and_refuses_withdrawal_with_open_card(edited):
    from pal.bunshin.ipc import BunshinManagerClient
    from tests.native_service_fixture import installed_services

    requests = []
    triage = []
    operations = iter(("reload", None, "start", None, "detach", None, "reload", None))

    def respond(req):
        # Restarting the manager can surface a workflow with no live role.
        # This private observation must not consume a scripted user step.
        if "<bunshin_triage_event>" in _message_texts({"messages": req["messages"][-1:]}):
            triage.append(req)
            return _text_reply("triaged", "Triage received.")
        requests.append(req)
        n = len(requests)
        op = next(operations)
        if op is None:
            return _text_reply(f"done{n}", "Checked.")
        if op == "start":
            return _tool_calls_reply("start", [("task", "start_bunshin_workflow", {
                "title": "research", "profile": "general.generic", "workspace": {"kind": "managed_git"},
                "goal": "Write a note", "execution_mode": "direct", "result_recipient": "channel",
                "role_overrides": {"implementation": None}, "task_spec": {"objective": "Write a note"},
            })])
        return _tool_calls_reply(f"reply{n}", [(f"op{n}", "call_tool", {
            "alias": "manage_plugin", "arguments": {"name": "bunshin", "operation": op},
        })])

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, "bunshin", management=True), socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
                private = root / "sidecars/bunshin"
                client = BunshinManagerClient(private, request_timeout_seconds=5)
                first = client.health_sync()["manager_pid"]
                peer.settimeout(25)
                peer.connect(str(root / "pal.sock"))
                with peer.makefile("rb") as stream:
                    def turn():
                        n = len(requests) + 1
                        peer.sendall(pack_sidecar_message(dict(type="user_message", request_id=f"req-{n}", text=f"Step {n}", attachments=[])))
                        frames = []
                        while not frames or frames[-1]["type"] not in {"done", "llm_done", "error"}:
                            frames.append(read_sidecar_message_sync(stream))
                        assert "Checked." in "".join(f.get("text") or "" for f in frames), frames
                        assert len(requests) == n + 1
                        msg = next(m for m in requests[-1]["messages"] if m.get("tool_call_id") == ("task" if n == 3 else f"op{n}"))
                        return _message_texts({"messages": [msg]})

                    reloaded = json.loads(turn())
                    assert reloaded["status"] == "ok" and reloaded["logical_unload_committed"]
                    generation = reloaded["generation"]
                    assert generation > 1
                    second = client.health_sync()["manager_pid"]
                    assert second != first
                    assert "research" in turn()

                    def busy():
                        receipt = turn()
                        assert '"attached":true' in receipt and '"logical_unload_committed":false' in receipt, receipt
                        assert '"status":"error"' in receipt and f'"generation":{generation}' in receipt, receipt
                        assert client.health_sync()["manager_pid"] == second

                    _replay_task_question(private, client, peer, stream, before_click=busy, edited=edited)
                    receipt = turn()
                    assert '"status":"ok"' in receipt, receipt
                    assert client.health_sync()["manager_pid"] != second
                    assert all(req["tools"] == requests[0]["tools"] for req in requests)
            assert len(triage) <= 1
    finally:
        server.shutdown()
        server.server_close()


def _deliver_external_note(root, client, *, file=False, card=False, at_fence=False):
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
        peer.settimeout(15)
        peer.connect(str(root / "pal.sock"))
        with peer.makefile("rb") as stream:
            peer.sendall(pack_sidecar_message(dict(type="user_message", request_id="req-1", text="Prepare a note.", attachments=[])))
            if at_fence:
                frames = []
                while not frames or frames[-1]["type"] != "llm_done":
                    frames.append(read_sidecar_message_sync(stream))
                    assert frames[-1]["type"] not in {"error", "llm_error"}, frames
                assert any(f.get("text") == "Observation complete" for f in frames)
                return frames
            frames = []
            while not frames or frames[-1]["type"] not in {"done", "llm_done", "error"}:
                frames.append(read_sidecar_message_sync(stream))
            assert "Submission checked." in "".join(f.get("text") or "" for f in frames), frames
            if card:
                _replay_task_question(root / "sidecars/bunshin", client, peer, stream)
                return frames
            service, workflow_id = _submit_product(root / "sidecars/bunshin", client, file=file)
            if file:
                attachment = read_sidecar_message_sync(stream)
                assert attachment["type"] == "attachment" and attachment["file_name"] == "note.md", attachment
                assert Path(attachment["path"]).read_text() == "private working note"
            text = read_sidecar_message_sync(stream)
            if file:
                assert attachment["request_id"] == text["request_id"]
            done = read_sidecar_message_sync(stream)
            assert text["type"] == "text_delta" and text["text"] == "Observation complete", text
            assert text["request_id"].startswith("task-notification:")
            assert done["type"] == "done" and done["request_id"] == text["request_id"]
            _verify_primary(service, workflow_id, text["request_id"], file=file)
            inbox = next((path for path in (root / "sidecars/.inbox", root / "data") if path.is_dir())) / "background-inbox.sqlite3"
            deadline = time.monotonic() + 10
            while True:
                if inbox.exists():
                    with sqlite3.connect(inbox) as conn:
                        if conn.execute("SELECT 1 FROM sqlite_master WHERE name='results'").fetchone() and conn.execute(
                                "SELECT count(*) FROM results WHERE delivery_status='delivered' AND consumed=0").fetchone()[0] == 1 + int(file):
                            break
                assert time.monotonic() < deadline, inbox
                time.sleep(.04)
            for index in range(2):
                peer.sendall(pack_sidecar_message(dict(type="user_message", request_id=f"next-{index}", text="Continue.", attachments=[])))
                while (reply := read_sidecar_message_sync(stream))["type"] != "llm_done":
                    assert reply["type"] != "error", reply
            with sqlite3.connect(inbox) as conn:
                assert conn.execute("SELECT COUNT(*) FROM results WHERE consumed=0").fetchone()[0] == 0
            return frames


_TASK_MEMORY_ORACLE = """
import asyncio, json, sys
from types import SimpleNamespace
from unittest.mock import Mock, AsyncMock
from pal.bunshin.source import BunshinControlEventHandler
from pal.foundation import EventEnvelope
from pal.memory.review import MemoryReviewService
from pal.shared import EventKind, SourceKind

reviews = MemoryReviewService(SimpleNamespace(l3_selector=SimpleNamespace(active_provider_id="sqlite_vec_l3")))
memory = SimpleNamespace(stage_memory_proposal=reviews.stage_payload)
provider = Mock()
provider.delivered_event_parts.return_value = set()
handler = BunshinControlEventHandler(provider, SimpleNamespace(deliver=AsyncMock(return_value=True)))
event = EventEnvelope(event_kind=EventKind.BUNSHIN_TERMINAL, source_kind=SourceKind.BUNSHIN, payload=json.load(sys.stdin))
asyncio.run(handler.handle(event, SimpleNamespace(port_registry=SimpleNamespace(optional=lambda key: memory))))
assert provider.settle_event.call_args.kwargs["accepted"]
with reviews.connection() as db:
    digest, state = db.execute("SELECT source_hash,state_json FROM memory_reviews").fetchone()
print(json.dumps([digest, json.loads(state)]))
"""


def _pending_task_memory(root, site, *, stale, invalid):
    from pal.bunshin.service import BunshinWorkflowService
    from tests.test_native_role_memory_source import seed, source, update
    from tests.isolated_demo.developer.test_native_compact_proposals import INITIALIZE, RAW_CANDIDATES, _legacy

    assert _legacy(root, INITIALIZE, None) == "initial"
    manifest = root / "plugins/_builtin/sqlite_vec_l3/plugin.toml"
    manifest.parent.mkdir(parents=True)
    manifest.write_bytes((site / "pal/plugins_builtin/sqlite_vec_l3/plugin.toml").read_bytes())
    service = BunshinWorkflowService(root / "sidecars/bunshin")
    service.create_task({
        "task_id": "task", "title": "Review", "objective": "Check proposals", "profile": "general.generic",
        "workspace": {"kind": "managed_git"}, "actor": "pal", "source_channel": "telegram",
        "delivery_binding": {"channel_id": "telegram-fixture", "channel_kind": "telegram",
                             "control_scope_key": "telegram-fixture:100:7:200",
                             "reply_target": {"chat_id": "100", "user_id": "200", "thread_id": "7", "message_id": "11",
                                              "control_scope_key": "telegram:telegram-fixture:100:7"}},
    })
    seed(service.repository)
    if stale:
        update(service.repository, "dag_node_run", state="SUPERSEDED")
    candidates = RAW_CANDIDATES[1:] if invalid else RAW_CANDIDATES
    service.repository.deliveries.enqueue_task_delivery(
        task_id="task", workflow_id="workflow", event_kind="terminal", dedup_key="task-memory",
        payload={"invocation_id": "invocation", "payload": {"memory_candidates": candidates,
                 "source_dependencies": source()["source_dependencies"], "summary": "not for presentation"}},
    )
    return service.repository.deliveries


def _check_task_memory(root, store, *, stale, invalid=False):
    from tests.isolated_demo.developer.test_native_compact_proposals import _states, _provider_rows

    deadline = time.monotonic() + 12
    while True:
        states = _states(root)
        row = store.latest_task_delivery(task_id="task", workflow_id="workflow", event_kind="terminal")
        if row["status"] == "delivered" and states and next(iter(states.values()))["status"] == ("authorized" if stale else "completed"):
            break
        assert time.monotonic() < deadline, (row["status"], [s["status"] for s in states.values()])
        time.sleep(.05)
    state, = states.values()
    assert state["source"]["source_kind"] == "bunshin" and state["source"]["source_ref"] == "invocation"
    assert state["source"]["task_id"] == "task" and state["source"]["workflow_id"] == "workflow"
    assert state["source"]["source_dependencies"]["node_run_id"] == "node"
    assert row["status"] == "delivered"
    assert store.delivered_task_delivery_parts(row["delivery_id"]) == ("memory_proposals",)
    assert len(_provider_rows(root)["receipts"]) == int(not stale and not invalid)
    from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
    digest, expected = _legacy(root, _TASK_MEMORY_ORACLE, {
        **row["payload"]["payload"], "event_kind": "terminal", "task_id": "task", "workflow_id": "workflow",
        "invocation_id": "invocation", "route": state["route"],
    })
    with sqlite3.connect(root / "memory/archive.sqlite3") as db:
        assert db.execute("SELECT source_hash FROM memory_reviews").fetchall() == [(digest,)]
    for key in ("batch_id", "source", "diagnostics", "provider_id"):
        assert state[key] == expected[key]
    facts = _provider_rows(root)["facts"]
    if stale or invalid:
        assert not facts
        assert [d["content"] for d in state["drafts"]] == [d["content"] for d in expected["drafts"]]
    else:
        # Successful submission erases the draft in both implementations.
        assert state["drafts"] == []
        assert [fact[:3] for fact in facts] == [
            tuple(d["content"][key] for key in ("title", "summary", "search_text")) for d in expected["drafts"]
        ]


@pytest.mark.parametrize("scenario", ["queries", "rollback", "missing_sibling", "submit", "control", "product", "small_window", "notify", "notify_card", "notify_file", "notify_fence", "telegram", "telegram_rebind", "telegram_memory", "telegram_memory_stale", "telegram_memory_invalid", "telegram_card", "telegram_lost", "telegram_file", "telegram_file_lost", "telegram_scheduled", "telegram_scheduled_ack"])
def test_installed_resident_owns_declared_manager(scenario):
    from pal.bunshin.ipc import BunshinManagerClient

    location = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not location:
        pytest.skip("requires an isolated installation")
    prefix = Path(location).absolute()
    python = prefix / "bin/python"
    site = Path(subprocess.check_output(
        [python, "-I", "-c", "import pal, pathlib; print(pathlib.Path(pal.__file__).parents[1])"], text=True,
    ).strip())
    assert site.is_relative_to(prefix)
    env = dict(os.environ, PAL_SYNTHETIC_HOST_KEY="private-fixture-key", NO_PROXY="127.0.0.1,localhost")
    for name in ("PYTHONPATH", "PYTHONHOME", "PAL_NATIVE_LIVE_DIR", "PAL_NATIVE_MODEL_BUILD"):
        env.pop(name, None)
    requests = []
    scheduled = scenario.startswith("telegram_scheduled")
    primary_sent = scenario == "telegram_scheduled_ack"
    rebind = scenario == "telegram_rebind"
    telegram = scenario.startswith("telegram")
    memory = scenario.startswith("telegram_memory")
    stale = scenario.endswith("_stale")
    invalid = scenario.endswith("_invalid")
    file = "_file" in scenario
    lost = scenario.endswith("_lost")
    submission = (telegram and not scheduled) or scenario in {"submit", "control", "product", "notify", "notify_card", "notify_file", "notify_fence"}

    def respond(req):
        requests.append(req)
        if scheduled:
            return _text_reply(f"handoff-{len(requests)}", "Received.")
        if submission:
            if len(requests) == 1:
                return _tool_calls_reply("start", [("task", "start_bunshin_workflow", {
                    "title": "research", "profile": "general.generic", "workspace": {"kind": "managed_git"},
                    "goal": "Write a note", "execution_mode": "direct", "result_recipient": "channel" if scenario not in {"submit", "control", "product"} else "resident",
                    "role_overrides": {"implementation": None}, "task_spec": {"objective": "Write a note"},
                })])
            if scenario == "notify_fence" and len(requests) == 2:
                service, workflow_id = _submit_product(private, client)
                _verify_primary(service, workflow_id)
                inbox = root / "sidecars/.inbox/background-inbox.sqlite3"
                deadline = time.monotonic() + 6
                while True:
                    if inbox.exists():
                        with sqlite3.connect(inbox) as conn:
                            if conn.execute("SELECT COUNT(*) FROM results WHERE delivery_status='delivered'").fetchone()[0]:
                                break
                    assert time.monotonic() < deadline
                    time.sleep(.04)
                return _tool_calls_reply("check", [("catalog", "call_tool", {"alias": "read_bunshin_catalog", "arguments": {}})])
            if rebind and len(requests) == 2:
                return _tool_calls_reply("rebind", [("change", "call_tool", {
                    "alias": "rebind_bunshin_task_delivery",
                    "arguments": {"task": "research", "channel_name": "telegram-fixture"},
                })])
            if scenario == "product" and len(requests) == 2:
                service, workflow_id, product = _prepare_product(private)
                assert product.pop("workflow_id") == workflow_id
                with pytest.raises(ValueError, match="Unknown external product target"):
                    service.external_product_workflow(target="node", node_run_id=product["node_run_id"], actor="other")
                return _tool_calls_reply("product", [("external", "call_tool", {
                    "alias": "submit_bunshin_external_product", "arguments": product,
                })])
            if scenario == "control" and len(requests) == 2:
                return _tool_calls_reply("cancel", [("cancel-task", "call_tool", {
                    "alias": "control_bunshin_workflow", "arguments": {"task": "research", "operation": "cancel"},
                })])
            return _text_reply("finished", "Submission checked.")
        if len(requests) == 1:
            return _tool_calls_reply("first", [("catalog", "call_tool", {"alias": "read_bunshin_catalog", "arguments": {}})])
        if len(requests) == 2:
            return _tool_calls_reply("second", [("tasks", "call_tool", {"alias": "search_bunshin_tasks", "arguments": {}})])
        return _text_reply("final", "Catalog complete.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            db = _seed(root, url)
            with sqlite3.connect(db) as conn:
                if scenario != "small_window":
                    conn.execute("UPDATE llm_endpoints SET context_window=65536")
                conn.execute("DELETE FROM channel_endpoints")
                conn.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                             ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                              "{}", "{}", "created", "original", None))
            if scenario == "notify_fence":
                config = root / "config.toml"
                config.write_text(config.read_text().replace("request_timeout_seconds=3", "request_timeout_seconds=15"))
            private = root / "sidecars/bunshin"
            private.parent.mkdir(mode=0o700)
            private.mkdir(mode=0o700)
            config = {"protocol":"pal.sidecar.v1", "providers":{"bunshin":{}}}
            (root / "config").mkdir(exist_ok=True)
            (root / "config/native_tool_providers.json").write_text(json.dumps(config))
            manifest = root / "plugins/_builtin/bunshin/plugin.toml"
            manifest.parent.mkdir(parents=True)
            manifest.write_bytes((site / "pal/plugins_builtin/bunshin/plugin.toml").read_bytes())
            cmd = [prefix / "bin/pal-native", "run", "--runtime-root", root,
                   "--installed-language-python", python, "--installed-language-path", site]
            if telegram:
                from tests.isolated_demo.developer.test_native_telegram_physical import _endpoint_row
                _endpoint_row(db, retain=rebind or scheduled)
                checkout = Path(__file__).resolve().parents[1]
                shutil.copytree(checkout / "providers/telegram", root / "channel/providers/telegram",
                                ignore=shutil.ignore_patterns("__pycache__"))
                sdk = root / "sdk/telegram"
                sdk.mkdir(parents=True)
                shutil.copyfile(checkout / "tests/isolated_demo/developer/telegram_physical_sdk_fixture.py", sdk / "__init__.py")
                (sdk / "ext.py").write_text("from . import ApplicationBuilder, TypeHandler")
                (sdk / "request.py").write_text("from . import HTTPXRequest")
                (sdk / "error.py").write_text("from . import BadRequest")

                env["PAL_NATIVE_TELEGRAM_FIXTURE_MODE"] = ("task-card" if scenario == "telegram_card" else
                                                           "task-notice-lost" if lost else "task-notice")
            if rebind or scheduled:
                env["PAL_NATIVE_TELEGRAM_FIXTURE_MODE"] = "task-rebind"
            if scheduled:
                from tests.test_bunshin_background_engine import _seed_scheduled_packet

                manager, wid, old_row, _ = _seed_scheduled_packet(private, {
                    "channel_id": "telegram-fixture", "channel_kind": "telegram",
                    "control_scope_key": "telegram-fixture:100:7:200",
                    "reply_target": {"chat_id": "100", "user_id": "200", "thread_id": "7", "message_id": "11",
                                     "control_scope_key": "telegram:telegram-fixture:100:7"},
                }, primary_sent=primary_sent)
                store = manager.workflow_service.repository.deliveries
                inbox = private / "data/background-inbox.sqlite3"
                exchange = private.parent / ".inbox"
                exchange.mkdir(mode=0o700)
                with sqlite3.connect(inbox) as source, sqlite3.connect(exchange / inbox.name) as dest:
                    source.backup(dest)
            if memory:
                env["PAL_NATIVE_TELEGRAM_FIXTURE_MODE"] = "task-memory-invalid" if invalid else "task-memory"
                store = _pending_task_memory(root, site, stale=stale, invalid=invalid)
            if telegram:
                events = root / "telegram.jsonl"
                script = root / "channel/providers/telegram/channel_host.py"
                script.write_text("import sys, os\n"
                                  f"sys.path.insert(0, {str(sdk.parent)!r})\n"
                                  f"os.environ['PAL_NATIVE_TELEGRAM_FIXTURE_MODE'] = {env['PAL_NATIVE_TELEGRAM_FIXTURE_MODE']!r}\n"
                                  f"sys.stdout = open({str(events)!r}, 'a', buffering=1)\n" + script.read_text())
            if scenario == "missing_sibling":
                (root / "config/native_tool_providers.json").write_text(json.dumps({
                    **config, "providers": {"bunshin": {}, "missing_after_bunshin": {}},
                }))
            if scenario == "rollback":
                # A malformed host binding is fatal. An absent optional device
                # merely leaves its own grant inactive.
                (root / "config/native_tool_providers.json").write_text(json.dumps({
                    **config, "links": [{"consumer": "bunshin", "provider": "bunshin",
                                         "service": "workflows.background.v1"}],
                }))
                failed = subprocess.run(cmd, capture_output=True, text=True, env=env, cwd=root, timeout=30)
                assert failed.returncode == 1, (failed.stdout, failed.stderr)
                assert "native_tool_facet_open" in failed.stdout, (failed.stdout, failed.stderr)
                assert not (private / "data/bunshin/bunshin.sqlite3").exists()
                assert not (private / "data/bunshin/manager.sock").exists()
                assert not (private / "data/bunshin-role/role.sock").exists()
                assert "Native tool rollback failed" not in failed.stderr
                assert not requests
                return
            log = tempfile.TemporaryFile()
            proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=log, text=True, env=env, cwd=root)
            try:
                _read_ready_event(proc)
                wait_for_initial_devices(proc, log, 20)
                client = BunshinManagerClient(private, request_timeout_seconds=5)
                health = client.health_sync()
                assert health["native_memory_checks"] is True and health["manager_pid"] != proc.pid
                maps = Path(f"/proc/{proc.pid}/maps")
                if maps.is_file():
                    assert "libpython" not in maps.read_text() and "_pal_plugin_manager.so" not in maps.read_text()
                    assert os.getpgid(health["manager_pid"]) == health["manager_pid"]
                if scheduled:
                    from pal.foundation.background_inbox import BackgroundInbox

                    deadline = time.monotonic() + 12
                    # The pending set can be empty while a delivery is leased.
                    while True:
                        final = store.latest_task_delivery(task_id="__PROACTIVE__", workflow_id=wid, event_kind="workflow_terminal")
                        if final and final["status"] == "delivered" and BackgroundInbox(root).pending():
                            break
                        assert time.monotonic() < deadline, final
                        time.sleep(.05)
                    assert final["status"] == "delivered" and final["delivery_id"] == old_row["delivery_id"]
                    assert final["payload"] == old_row["payload"]
                    assert store.delivered_task_delivery_parts(final["delivery_id"]) == ("attachment:0", "primary")
                    handoff, = BackgroundInbox(root).pending()
                    assert handoff["delivery_status"] == "delivered" and handoff["next_steps"] == ["Grade on reply"]
                    assert not requests
                    for index in (1, 2):
                        frames = _send_socket_turn(root / "pal.sock", "Check handoff.", f"handoff-{index}")
                        assert frames[-1]["type"] == "llm_done" and len(requests) == index
                        assert not BackgroundInbox(root).pending()
                        text = _message_texts(requests[-1])
                        assert text.count(json.dumps(handoff, ensure_ascii=False)) == 1
                        assert "private fixture answer" not in text and "telegram-fixture" not in text
                elif memory:
                    _check_task_memory(root, store, stale=stale, invalid=invalid)
                    assert not requests
                elif rebind:
                    frames = _send_socket_turn(root / "pal.sock", "Create research and change its destination.")
                    assert "Submission checked." in "".join(f.get("text") or "" for f in frames), frames
                    assert len(requests) == 3 and requests[2]["tools"] == requests[0]["tools"]
                    assert all(key not in json.dumps(requests) for key in ("100:root:200", "chat_id", "req-1", "fixture-socket"))
                    service, workflow_id = _submit_product(private, client)
                    _verify_primary(service, workflow_id)
                elif telegram:
                    (sdk / "workflow-ready").touch()
                    deadline = time.monotonic() + 15
                    while len(requests) < 2:
                        assert time.monotonic() < deadline, len(requests)
                        time.sleep(.05)
                    if scenario == "telegram_card":
                        _replay_task_question(private, client, None, None)
                    else:
                        service, workflow_id = _submit_product(private, client, file=file)
                        _verify_primary(service, workflow_id, lost=lost, file=file)
                    assert len(requests) == 2
                    assert all("telegram-fixture" not in json.dumps(req) and "100:7:200" not in json.dumps(req) for req in requests)
                elif scenario == "small_window":
                    frames = _send_socket_turn(root / "pal.sock", "List available profiles.")
                    assert not requests and "context capacity" in frames[-1]["error_text"]
                elif submission:
                    frames = (_deliver_external_note(root, client, file=file, card=scenario == "notify_card", at_fence=scenario == "notify_fence") if scenario.startswith("notify") else
                              _send_socket_turn(root / "pal.sock", "Create the research task with an external product."))
                    assert "Submission checked." in "".join(f.get("text") or "" for f in frames), frames
                    if scenario == "notify_fence":
                        assert len(requests) == 3
                        assert "Observation complete" not in _message_texts(requests[1])
                        assert _message_texts(requests[2]).count("Observation complete") == 1
                        assert "Bunshin catalog:" in _message_texts(requests[2])
                        with sqlite3.connect(root / "sidecars/.inbox/background-inbox.sqlite3") as conn:
                            assert conn.execute("SELECT COUNT(*) FROM results WHERE consumed=1").fetchone()[0] == 1
                    elif scenario in {"notify", "notify_file"}:
                        assert len(requests) == 4
                        for req in requests[2:]:
                            contents = _message_texts(req)
                            assert contents.count("Observation complete") == 1
                            assert contents.count("Attachment delivered: note.md") == int(file)
                            assert "external-note/" not in contents
                    else:
                        assert len(requests) == (3 if scenario in {"control", "product"} else 2)
                    if scenario == "product":
                        assert "external product imported" in _message_texts(requests[2]), _message_texts(requests[2])[-1200:]
                        assert requests[2]["tools"] == requests[0]["tools"]
                    if scenario == "control":
                        assert "bunshin workflow control requested" in _message_texts(requests[2]), _message_texts(requests[2])[-1200:]
                        assert requests[2]["tools"] == requests[0]["tools"]
                        assert "control_bunshin_workflow" not in {t["function"]["name"] for t in requests[0]["tools"]}
                    assert "bunshin workflow created" in _message_texts(requests[1]), _message_texts(requests[1])[-1200:]
                    assert all("fixture-socket" not in json.dumps(req) and "req-1" not in json.dumps(req) for req in requests)
                else:
                    frames = _send_socket_turn(root / "pal.sock", "List available profiles.")
                    assert "Catalog complete." in "".join(f.get("text") or "" for f in frames), frames
                assert client.health_sync()["manager_pid"] == health["manager_pid"]
                if submission and not memory:
                    from pal.bunshin.service import BunshinWorkflowService

                    service = BunshinWorkflowService(private)
                    task_id = service.resolve_task_selector(selector="research", actor="pal")
                    assert len(service.repository.queries.workflow_ids()) == (2 if scenario.endswith("_card") else 1)
                    if scenario == "product":
                        workflow_id, = service.repository.queries.workflow_ids()
                        assert all(workflow_id not in json.dumps(req) for req in requests)
                        assert any(n.payload.get("external_submission", {}).get("id") == "external-1"
                                   for n in service.repository.queries.list_workflow_snapshots(workflow_id))
                    if scenario == "control":
                        workflow_id, = service.repository.queries.workflow_ids()
                        assert service._workflow_snapshot(workflow_id).state in {"CANCEL_REQUESTED", "CANCELLING", "CANCELLED"}
                    binding = service.repository.delivery_bindings.read_task_delivery(task_id)["current"]
                    if telegram:
                        assert binding["channel_id"] == "telegram-fixture"
                        assert binding["control_scope_key"] == ("telegram-fixture:100:root:200" if rebind else "telegram-fixture:100:7:200")
                    else:
                        assert binding["channel_id"] == "fixture-socket"
                        assert binding["reply_target"]["request_id"] == ("req-rebound" if scenario == "notify_card" else "req-1")
                    assert requests[0]["tools"] == requests[1]["tools"]
                    assert sum(t["function"]["name"] == "start_bunshin_workflow" for t in requests[0]["tools"]) == 1
            finally:
                proc.send_signal(signal.SIGINT)
                out, _ = proc.communicate(timeout=25)
                log.seek(0)
                err = log.read().decode()
                log.close()
                if proc.returncode:
                    print(err)
            assert proc.returncode == 0, (out, err)
            if scenario == "missing_sibling":
                assert "no admitted declaration for missing_after_bunshin, grant inactive" in err
            if telegram:
                out += events.read_text()
                messages = [json.loads(line) for line in out.splitlines()]
                sent = [m for m in messages if m["event"] == "telegram_send" and m["text"] == "Observation complete"]
                if scheduled:
                    notices = [m for m in messages if m["event"] == "telegram_send"]
                    assert [m["text"] for m in notices] == ([] if primary_sent else ["Question text only"])
                    assert all(m["message_thread_id"] == 7 for m in notices)
                    assert "Grade on reply" not in out and "answer-key.md" not in out
                elif memory:
                    assert len([m for m in messages if m["event"] == "telegram_task_review_callback"]) == (0 if invalid else 2)
                    if invalid:
                        assert "Extraction normalized or skipped" in out and "telegram_keyboard" not in out
                    assert "not for presentation" not in out
                    if stale:
                        assert "source is invalid" in out, messages
                        _check_task_memory(root, store, stale=True)
                elif scenario == "telegram_card":
                    assert [m["text"] for m in messages if m["event"] == "telegram_task_callback"] == ["Selection received."], messages
                    assert len([m for m in messages if m["event"] == "telegram_keyboard_revoked"]) == 1, messages
                else:
                    assert len(sent) == 1 and sent[0].get("message_thread_id") == (None if rebind else 7), messages
                    if rebind:
                        assert not sent[0].get("reply_to_message_id")
                documents = [m for m in messages if m["event"] == "telegram_document"]
                assert len(documents) == int(file), messages
                if file:
                    assert messages.index(documents[0]) < messages.index(sent[0])
                    assert documents[0]["filename"] == "note.md" and documents[0]["message_thread_id"] == 7
            assert not (private / "data/bunshin/manager.sock").exists()
            assert not (private / "data/bunshin-role/role.sock").exists()
    finally:
        server.shutdown()
        server.server_close()
    if submission or scheduled or scenario == "small_window":
        return
    assert len(requests) == 3 and "Bunshin catalog:" in _message_texts(requests[1])
    assert "Bunshin task search:" in _message_texts(requests[2])
    assert all("fixture-socket" not in json.dumps(req) and "req-1" not in json.dumps(req) for req in requests)


def test_exclusive_detach_reports_failed_child(tmp_path, monkeypatch):
    from unittest.mock import Mock
    from pal.bunshin.capabilities import BunshinManagerProvider

    provider = BunshinManagerProvider(tmp_path, native_model_service=True, exclusive_attachment=True)
    child = Mock(pid=2001, returncode=7)
    child.poll.return_value = 7
    provider.process = child
    provider._attached = True
    monkeypatch.setattr(provider, "_request_graceful_shutdown", lambda: pytest.fail("foreign shutdown"))
    with pytest.raises(RuntimeError, match="status 7"):
        provider.detach_manager()
    child.terminate.assert_not_called()
    assert provider.process is None


def test_tool_session_cannot_change_lifecycle_owner_in_place(tmp_path):
    root = str(tmp_path)
    assert facet.open_tool_facet(root) == 0
    try:
        assert facet.open_tool_facet(root, "pal.plugins_builtin.bunshin.native_tools") == 1
        assert facet.open_tool_facet(root) == 0
    finally:
        assert facet.close_tool_facet(root) == 0


def test_retired_reader_cannot_capture_a_turn_after_reattach(tmp_path, monkeypatch):
    from contextlib import nullcontext
    from pal.plugins_builtin.bunshin import native_tools

    _declare(tmp_path)
    readers = []
    module = native_tools.__name__
    root = str(tmp_path)

    def register(add, root, policy, capture):
        readers.append(capture)
        add(facet.FacetToolDescriptor("query", "op_query", "query", {}, is_parallel_safe=False, mode="indirect"), lambda *_: None)
        return facet.FacetToolSession(events=facet.FacetTaskEvents(42, lambda: 0, lambda *_: 1))

    monkeypatch.setattr(native_tools, "register_owned_native_tools", register)
    monkeypatch.setattr(facet, "registration_imports", lambda *_: nullcontext())
    assert facet.open_installed_tool_facet(root, module, (("bunshin", "0.1.0", True),)) == 0
    try:
        assert facet.lifecycle_tool_facet(root, 1, "turn", "a", "socket", '{"session_id":"A"}', "scope-a") == 0
        assert json.loads(fixture_calls.stage_tool_generation(root, 1, 2, module, False))["ok"]
        assert readers[0]("turn")["channel_id"] == "a"
        assert facet.task_event_binding(root, 2) == (-1, "")
        assert fixture_calls.release_tool_generation(root, 1) == 0
        assert json.loads(fixture_calls.stage_tool_generation(root, 2, 3, module, True))["ok"]
        assert fixture_calls.release_tool_generation(root, 2) == 0
        with pytest.raises(RuntimeError, match="unavailable"):
            readers[0]("turn")
        assert readers[1]("turn")["channel_id"] == "a"
        assert facet.lifecycle_tool_facet(root, 4, "turn") == 0
    finally:
        assert facet.close_tool_facet(root) == 0


def test_task_event_binding_survives_route_changes_but_not_descriptor_reuse(tmp_path, monkeypatch):
    import sys
    from types import ModuleType

    calls = []
    owner = ModuleType("fixture_events")
    ordinary = ModuleType("fixture_other")

    def register_owner(*_):
        def record(*args):
            calls.append(args)
            return 1

        return facet.FacetToolSession(events=facet.FacetTaskEvents(42, record, record, record))

    def register_other(add, *_):
        add(facet.FacetToolDescriptor("other", "op_other", "other", {}, is_parallel_safe=False, mode="indirect"), lambda *_: None)

    owner.register_owned_native_tools = register_owner
    ordinary.register_native_tools = register_other
    for module in (owner, ordinary):
        module.PAL_TOOL_FACET_API = 3
        monkeypatch.setitem(sys.modules, module.__name__, module)
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(
        json.dumps({"modules": [owner.__name__, ordinary.__name__]})
    )
    root = str(tmp_path)
    selection = ("card", "choice", None, "socket", "endpoint", "scope")
    assert facet.open_tool_facet(root, owner.__name__) == 0
    try:
        fd, token = facet.task_event_binding(root, 1)
        assert fd == 42 and token
        assert facet.take_task_event(root, token) == 1
        fixture_calls.stage_tool_generation(root, 1, 2, ordinary.__name__, False)
        assert facet.task_event_binding(root, 2) == (fd, token)
        assert fixture_calls.release_tool_generation(root, 2) == 0  # discarded candidate
        fixture_calls.stage_tool_generation(root, 1, 3, ordinary.__name__, False)
        assert fixture_calls.release_tool_generation(root, 1) == 0
        assert facet.task_event_binding(root, 1) == (-1, "")
        assert facet.task_event_binding(root, 3) == (fd, token)
        assert facet.settle_task_event(root, token, "claim", 1) == 1
    finally:
        assert facet.close_tool_facet(root) == 0

    assert facet.take_task_event(root, token) == 3
    assert facet.open_tool_facet(root, owner.__name__) == 0
    try:
        reused, current = facet.task_event_binding(root, 1)
        assert reused == fd and current != token
        assert facet.take_task_event(root, token) == 3
        assert facet.settle_task_event(root, token, "claim", 1) == 3
        assert facet.select_task_action(root, token, selection) == 2
        assert facet.select_task_action(root, current, selection) == 1
        assert calls == [(), ("claim", 1), (selection,)]
    finally:
        assert facet.close_tool_facet(root) == 0


def test_turn_delivery_is_exact_private_and_revoked(tmp_path, monkeypatch):
    import sys
    from types import ModuleType

    readers = []
    owner = ModuleType("fixture_owned")
    ordinary = ModuleType("fixture_plain")

    def register_owner(register, root, policy, capture):
        with pytest.raises(RuntimeError, match="registration"):
            capture("turn")
        readers.append(capture)

    owner.register_owned_native_tools = register_owner
    ordinary.register_native_tools = lambda register, root, policy: None
    for module in (owner, ordinary):
        module.PAL_TOOL_FACET_API = 3
        monkeypatch.setitem(sys.modules, module.__name__, module)
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(
        json.dumps({"modules": [owner.__name__, ordinary.__name__]})
    )
    root = str(tmp_path)
    first = ("a", "socket", '{"session_id":"A","request_id":"one"}', "scope-a")
    second = ("b", "socket", '{"session_id":"B","request_id":"two"}', "scope-b")
    for generation in range(2):
        assert facet.open_tool_facet(root, owner.__name__) == 0
        try:
            capture = readers[-1]
            default = ("tg", "telegram", '{"chat_id":"private"}', "scope-tg")
            assert facet.lifecycle_tool_facet(root, 1, "turn", *first, (default, default)) == 1
            assert facet.lifecycle_tool_facet(root, 1, "turn", destinations=(default,)) == 1
            assert facet.lifecycle_tool_facet(root, 1, "turn", *first, (default,)) == 0
            assert capture("turn", "tg")["reply_target"] == {"chat_id": "private"}
            assert capture("turn", "a") == capture("turn")
            assert facet.lifecycle_tool_facet(root, 1, "turn", *second) == 1
            assert facet.lifecycle_tool_facet(root, 2, "turn", *second) == 1
            assert facet.lifecycle_tool_facet(root, 1, "another", *second) == 0
            assert facet.lifecycle_tool_facet(root, 2, "turn") == 0
            capture("turn")["reply_target"].clear()
            assert capture("turn") == {"channel_id": "a", "channel_kind": "socket", "control_scope_key": "scope-a",
                                       "reply_target": {"session_id": "A", "request_id": "one"}}
            assert capture("another")["reply_target"]["session_id"] == "B"
            with pytest.raises(ValueError, match="no admitted"):
                capture("another", "tg")
            if generation:
                with pytest.raises(RuntimeError, match="unavailable"):
                    readers[0]("turn")
            for turn, kind in (("turn", 3), ("another", 4)):
                assert facet.lifecycle_tool_facet(root, kind, turn) == 0
                with pytest.raises(RuntimeError, match="unavailable"):
                    capture(turn)
                with pytest.raises(RuntimeError, match="unavailable"):
                    capture(turn, "tg")
            assert facet.lifecycle_tool_facet(root, 1, "reused", *first) == 0
        finally:
            assert facet.close_tool_facet(root) == 0
        with pytest.raises(RuntimeError, match="unavailable"):
            capture("reused")


@pytest.mark.parametrize("owned,ok,workflow", [
    (True, True, "w-private"), (False, True, "w-private"),
    (True, False, "w-private"), (True, True, "bad\0id"),
])
def test_result_checkpoint_identity_requires_successful_owned_reader(tmp_path, monkeypatch, owned, ok, workflow):
    from pal.plugins_builtin.bunshin import native_tools

    _declare(tmp_path)
    module = native_tools.__name__
    alias, canonical = "read_bunshin_task_result", "op_bunshin_read_task_result"

    def register(add, *_):
        def read(_args, _context):
            body = facet.FacetToolContext("read", "runtime_context", {"background_workflow_id": workflow})
            return facet.FacetToolOutcome(ok, "result", contexts=(body,))
        add(facet.FacetToolDescriptor(alias, canonical, "read", {}, is_parallel_safe=False, mode="indirect"), read)

    monkeypatch.setattr(native_tools, "register_owned_native_tools" if owned else "register_native_tools", register)
    root = str(tmp_path)
    assert facet.open_tool_facet(root, module if owned else "") == 0
    try:
        response = fixture_calls.invoke_tool_facet(root, ("turn", "c", alias, canonical, "{}", "indirect", 0, 0, 1))
        if "\0" in workflow:
            assert not response[0] and not response[12]
        elif owned and ok:
            assert response[12] == (("read", "runtime_context", "{}", (), workflow),)
        else:
            assert response[0] and len(response[12][0]) == 4
    finally:
        assert facet.close_tool_facet(root) == 0


@pytest.mark.parametrize("case", ["created", "lost", "malformed", "unbound", "invalid", "render_failed", "manager_rejected"])
def test_owned_workflow_submission_receipt(tmp_path, monkeypatch, case):
    from pal.bunshin.capabilities import BunshinManagerProvider
    from pal.bunshin.ipc import BunshinManagerClient

    _declare(tmp_path)
    PluginSettings(tmp_path).set("plugin.enabled:bunshin", True)
    calls = []

    def request(self, method, params=None):
        calls.append((method, params))
        if case == "lost":
            raise TimeoutError("private-route-secret")
        if case == "manager_rejected":
            from pal.bunshin.ipc import BunshinManagerRpcError
            raise BunshinManagerRpcError("private-diagnostic", kind="workflow_request_rejected",
                                         payload={"message": "profile is required", "diagnostic": "private-stack"})
        payload = {"status": "created", "workflow_id": "private-workflow", "task_name": "Quartz",
                   "result_recipient": "resident", "delivery_binding": params["delivery_binding"]}
        if case != "malformed":
            payload["task_id"] = "private-task"
        return payload

    monkeypatch.setattr(BunshinManagerProvider, "attach_manager", lambda self: None)
    monkeypatch.setattr(BunshinManagerProvider, "detach_manager", lambda self: None)
    monkeypatch.setattr(BunshinManagerClient, "request_sync", request)
    if case == "render_failed":
        def refuse(*args):
            raise ValueError("private-render-error")

        monkeypatch.setattr("pal.bunshin.workflow_capabilities._public_result", refuse)
    root = str(tmp_path)
    assert facet.open_tool_facet(root, "pal.plugins_builtin.bunshin.native_tools") == 0
    try:
        if case != "unbound":
            assert facet.lifecycle_tool_facet(root, 1, "turn", "local", "socket", '{"session_id":"private-route-secret"}', "scope") == 0
        args = {"title": "Quartz", "goal": "Read weather", "skill_refs": ["demo", "demo"]}
        if case == "invalid":
            args["actor"] = "foreign"
        reply = fixture_calls.invoke_tool_facet(root, (
            "turn", "c", "start_bunshin_workflow", "op_bunshin_start_workflow", json.dumps(args), "direct", 0, 0, 1,
        ))
        assert reply[0] and reply[11] is None and "private-" not in str(reply), reply
        if case in {"invalid", "unbound"}:
            assert not calls and reply[-1][:2] == ("rejected", "not_started"), reply
            return
        assert len(calls) == 1 and calls[0][0] == "start_workflow"
        submitted = calls[0][1]
        assert submitted["skill_refs"] == ["demo"] and submitted["actor"] == "pal"
        assert submitted["delivery_binding"]["reply_target"] == {"session_id": "private-route-secret"}
        if case == "created":
            assert reply[-1] == ("complete", "applied", None) and "Quartz" in reply[3], reply
            assert "Do not poll status" in reply[3] and "read_bunshin_task_result" in reply[3]
        elif case == "render_failed":
            assert reply[-1] == ("failed", "applied", "reconcile_first"), reply
        elif case == "manager_rejected":
            assert reply[-1] == ("rejected", "not_started", "correct_input"), reply
            assert "profile is required" in reply[3]
        else:
            assert reply[-1] == ("failed", "unknown", "reconcile_first"), reply
            assert "read_bunshin_task_status" in reply[3]
    finally:
        assert facet.close_tool_facet(root) == 0


@pytest.mark.parametrize("case", [
    "pause", "cancel", "resume", "archive", "restart_execution", "resolve_triage",
    "submit_human_decision", "answer_question", "submit_artifact", "submit_external_product",
    "rebind_task_delivery", "lost", "unbound", "mismatch", "bad_target",
    "missing_task", "lookup_lost", "malformed_lookup", "manager_rejected", "no_workflow", "no_restart", "private_lookup", "manager_error", "replay_failed",
])
def test_owned_indirect_manager_receipt(tmp_path, monkeypatch, case):
    from pal.bunshin.capabilities import BunshinManagerProvider
    from pal.bunshin.ipc import BunshinManagerClient

    _declare(tmp_path)
    PluginSettings(tmp_path).set("plugin.enabled:bunshin", True)
    calls = []
    workflow = "private-workflow"
    actor_tasks = []

    def request(self, method, params=None):
        if method == "resolve_task_workflow_selector":
            actor_tasks.append(params)
            if case == "missing_task":
                return {"status": "rejected", "error": "private-task"}
            if case == "lookup_lost":
                raise TimeoutError("private-route")
            if case == "malformed_lookup":
                return {"status": "resolved", "result": {"workflow_id": workflow}}
            if case == "private_lookup":
                raise ValueError("private-selector-error")
            if case in {"no_workflow", "no_restart"}:
                return {"status": "resolved", "result": {"task_id": "private-task", "workflow_id": ""}}
            return {"status": "resolved", "result": {"task_id": "private-task", "workflow_id": workflow}}
        if method == "resolve_task_selector":
            assert params == {"actor": "pal", "selector": "Quartz"}
            return {"status": "resolved", "result": {"task_id": "private-task"}}
        calls.append((method, params))
        if case == "lost":
            raise TimeoutError("private-route")
        if case == "replay_failed":
            from pal.bunshin.ipc import BunshinManagerRpcError
            raise BunshinManagerRpcError("private-diagnostic", kind="task_delivery_replay_failed",
                                         payload={"message": "private-internal"})
        if case == "manager_error":
            from pal.bunshin.ipc import BunshinManagerRpcError
            raise BunshinManagerRpcError("private-diagnostic", kind="manager", payload={"message": "private-internal"})
        if case == "manager_rejected":
            from pal.bunshin.ipc import BunshinManagerRpcError
            raise BunshinManagerRpcError("private-diagnostic", kind="workflow_request_rejected",
                                         payload={"message": "workflow is not eligible for this operation"})
        result = {"workflow_id": workflow, "state": "ACTIVE", "route": "private-route"}
        if case == "mismatch":
            return {**result, "status": "accepted", "workflow_id": "other"}
        if case == "rebind_task_delivery":
            return {"changed": False, "task_id": "private-task", "current": params["binding"]}
        if case == "submit_artifact":
            return {"status": "published", "name": "Guide", "artifact_type": "Note", "artifact_ref": {"id": "private-ref"}}
        if case == "submit_external_product":
            return {"status": "imported", "node_run_id": "node", "submission_id": "sub"}
        if case == "answer_question":
            return {"ok": True, "clarification": {"run_id": "private-run"}}
        if case == "archive":
            return {**result, "status": "archived", "archived": True, "already_archived": True}
        return {**result, "status": {"resume": "resumed", "restart_execution": "restart_requested",
                                     "resolve_triage": "triage_resolved"}.get(case, "accepted")}

    monkeypatch.setattr(BunshinManagerProvider, "attach_manager", lambda self: None)
    monkeypatch.setattr(BunshinManagerProvider, "detach_manager", lambda self: None)
    monkeypatch.setattr(BunshinManagerClient, "request_sync", request)
    root = str(tmp_path)
    assert facet.open_tool_facet(root, "pal.plugins_builtin.bunshin.native_tools") == 0
    try:
        if case != "unbound":
            assert facet.lifecycle_tool_facet(root, 1, "turn", "local", "socket", '{"session_id":"private-route"}', "scope") == 0
        method, args = {
            "no_restart": ("restart_execution", {"reason": "try again"}),
            "restart_execution": ("restart_execution", {"reason": "new attempt"}),
            "resolve_triage": ("resolve_triage", {"resolution": "resolved"}),
            "submit_human_decision": ("submit_human_decision", {"decision": "edit", "edit_instruction": "fix drift"}),
            "answer_question": ("answer_question", {"answer": "Yes"}),
            "submit_artifact": ("submit_artifact", {"name": "Guide", "artifact_type": "Note", "content": {}}),
            "submit_external_product": ("submit_external_product", {"workflow_id": workflow, "node_run_id": "node",
                                         "generation": 1, "submission_id": "sub", "result_text": "done"}),
            "rebind_task_delivery": ("rebind_task_delivery", {"channel_name": "local"}),
            "replay_failed": ("rebind_task_delivery", {"channel_name": "local"}),
            "bad_target": ("rebind_task_delivery", {"channel_name": "other"}),
        }.get(case, ("control_workflow", {"operation": case if case in {"resume", "archive", "cancel"} else "pause"}))
        if method not in {"submit_artifact", "submit_external_product"}:
            args["task"] = "Quartz"
        verb, noun = method.split("_", 1)
        alias = f"{verb}_bunshin_{noun}"
        reply = fixture_calls.invoke_tool_facet(root, (
            "turn", "call", alias, "op_bunshin_" + method, json.dumps(args), "indirect", 0, 0, 1,
        ))
        assert reply[0] and "private-" not in str(reply), reply
        if case in {"lookup_lost", "malformed_lookup", "missing_task", "no_workflow", "no_restart", "private_lookup"}:
            assert len(actor_tasks) == 1 and not calls
            assert reply[-1][1] == "not_started", reply
            if case == "no_restart":
                assert "Task has no active workflow to restart" in reply[3], reply
            if case == "no_workflow":
                assert "Task has no active workflow to control" in reply[3], reply
            if case == "missing_task":
                assert "task or workflow could not be resolved" in reply[3], reply
            return
        if case in {"unbound", "bad_target"}:
            if case == "bad_target":
                assert "channel_name has no available Task destination" in reply[3], reply
            assert not calls and reply[-1][:2] == ("rejected", "not_started"), reply
            return
        assert len(calls) == 1
        rpc, params = calls[0]
        assert rpc == {"resume": "resume_workflow", "archive": "archive_workflow",
                       "answer_question": "answer_workflow_question"}.get(case, method)
        if actor_tasks:
            assert actor_tasks[0]["actor"] == "pal" and actor_tasks[0]["selector"] == "Quartz"
            assert actor_tasks[0]["include_restarting"] == (case == "cancel")
            assert params["workflow_id"] == workflow
        if case == "replay_failed":
            assert reply[-1] == ("failed", "applied", "reconcile_first"), reply
            assert "binding changed" in reply[3] and "replay" in reply[3]
        elif case in {"lost", "mismatch", "manager_error"}:
            assert reply[-1] == ("failed", "unknown", "reconcile_first"), reply
        elif case == "manager_rejected":
            assert reply[-1] == ("rejected", "not_started", "correct_input"), reply
            assert "workflow is not eligible for this operation" in reply[3]
        else:
            effect = "none" if case in {"archive", "rebind_task_delivery"} else "applied"
            assert reply[-1] == ("complete", effect, None), reply
    finally:
        assert facet.close_tool_facet(root) == 0


def test_native_bunshin_mount_has_no_local_workflow_service(tmp_path):
    subprocess.run([sys.executable, "-c", """
from pathlib import Path
import sys
from pal.bunshin.ipc import BunshinManagerClient
from pal.plugins_builtin.bunshin.native_tools import _mount_tools

root = Path(sys.argv[1])
for owned in (False, True):
    tools = []
    session = _mount_tools(lambda descriptor, handler: tools.append(descriptor),
                           root, BunshinManagerClient(root), (lambda *_: {}) if owned else None)
    assert tools
    if session.close:
        session.close()
assert not list(root.iterdir())
assert "pal.bunshin.service" not in sys.modules
assert "pal.bunshin.workflow_catalog" not in sys.modules
assert "pal.llm.repository" not in sys.modules
""", str(tmp_path)], check=True, timeout=30, cwd=Path(__file__).resolve().parents[1] / "python")


def test_manager_query_contract_preserves_actor_and_selector_results(tmp_path):
    from pal.bunshin.service import BunshinWorkflowService
    from pal.bunshin.workflow_queries import ManagerWorkflowQueries, apply_workflow_query

    service = BunshinWorkflowService(tmp_path)
    for actor in ("pal", "other"):
        service.create_task(dict(title="Quartz", objective="Observe weather", profile="software_engineering.v2_coder",
                                 workspace={"kind": "new_project", "project_name": actor}, actor=actor, source_channel="local"))
    queries = ManagerWorkflowQueries(lambda method, data: apply_workflow_query(service, method, data))
    owners = set()
    for actor in ("pal", "other"):
        task = queries.resolve_task_selector(selector="Quartz", actor=actor)
        assert task == service.resolve_task_selector(selector="Quartz", actor=actor)
        owners.add(task)
        assert queries.resolve_task_workflow_selector(
            selector="Quartz", actor=actor, include_terminal=True,
        ) == (task, "")
        assert [row["task_id"] for row in queries.search_task_ledger({"actor": actor})["tasks"]] == [task]
    assert len(owners) == 2
    with pytest.raises(ValueError, match="No active"):
        queries.resolve_task_selector(selector="Quartz", actor="third")
    with pytest.raises(ValueError, match="actor"):
        queries.search_task_ledger({})
    with pytest.raises(ValueError, match="Unknown external"):
        queries.external_product_workflow(target="node", node_run_id="missing", actor="pal")
    with pytest.raises(ValueError, match="No submitted artifact"):
        queries.resolve_artifact_name(name="missing", actor="pal")


def test_manager_query_receipts_must_identify_the_requested_workflow():
    from pal.bunshin.workflow_queries import ManagerWorkflowQueries

    queries = ManagerWorkflowQueries(lambda *_: {"status": "ok", "task": {},
                                                "workflow": {"workflow_id": "other"}})
    with pytest.raises(RuntimeError, match="task status"):
        queries.task_status("task", workflow_id="expected")
    queries = ManagerWorkflowQueries(lambda *_: {"status": "resolved", "result": {"sha256": "invalid"}})
    with pytest.raises(RuntimeError, match="artifact reference"):
        queries.resolve_artifact_name(name="guide", actor="pal")


@pytest.mark.parametrize("bound", [False, True])
def test_triage_waits_for_idle_and_wakes_resident_once(bound):
    from pal.bunshin.service import BunshinWorkflowService
    from pal.bunshin.contracts import ActionEnvelope, AggregateType
    from tests.native_service_fixture import installed_services
    from tests.test_bunshin_checkpoint_lifecycle import seed_workflow_delivery
    from tests.test_bunshin_role_protocol import BunshinRoleProtocolTests

    requests = []
    role = BunshinRoleProtocolTests()

    def wait_for_delivery(status):
        deadline = time.monotonic() + 10
        while True:
            row = role.repository.deliveries.latest_task_delivery(
                task_id="task-router", workflow_id="workflow-router", event_kind="workflow_triage_required",
            )
            if row and row["status"] == status:
                return
            assert time.monotonic() < deadline, (row, len(requests))
            time.sleep(.05)

    def respond(req):
        requests.append(req)
        if len(requests) == 1 and bound:
            return _tool_calls_reply("start", [("task", "start_bunshin_workflow", {
                "title": "research", "profile": "general.generic", "workspace": {"kind": "managed_git"},
                "goal": "Write a note", "execution_mode": "direct", "result_recipient": "channel",
                "role_overrides": {"implementation": None}, "task_spec": {"objective": "Write a note"},
            })])
        if len(requests) == 1 + int(bound):
            if bound:
                task_id = BunshinWorkflowService(role.runtime_root).resolve_task_selector(selector="research", actor="pal")
                bindings = role.repository.delivery_bindings
                bindings.rebind_task_delivery(task_id="task-router", binding=bindings.read_task_delivery(task_id)["current"])
            # Enter twice while the foreground model request is still open.
            for _ in range(2):
                role.repository.transitions.dispatch(ActionEnvelope(
                    "ENTER_TRIAGE", "workflow-router", AggregateType.DAG_NODE_RUN, "node-router", "test",
                    payload={"blocker": {"kind": "task_requirement", "question": "Missing router fixture?"}},
                ))
            wait_for_delivery("pending")
            assert len(requests) == 1 + int(bound)
            return _text_reply("foreground", "Foreground done.")
        return _text_reply("observed", "Private observation handled.")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with installed_services(root, url, "bunshin"):
                role.initialize_role(root / "sidecars/bunshin")
                seed_workflow_delivery(role)
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
                    peer.settimeout(15)
                    peer.connect(str(root / "pal.sock"))
                    with peer.makefile("rb") as stream:
                        peer.sendall(pack_sidecar_message(dict(type="user_message", request_id="check",
                                                               text="Check status", attachments=[])))
                        frames = []
                        while not frames or frames[-1]["type"] not in {"done", "llm_done", "error"}:
                            frames.append(read_sidecar_message_sync(stream))
                        assert "Foreground done." in "".join(f.get("text") or "" for f in frames), frames
                        wait_for_delivery("delivered")
                        if bound:
                            reply = read_sidecar_message_sync(stream)
                            assert reply["request_id"].startswith("task-notification:")
                            assert reply["text"] == "Private observation handled."
                            assert read_sidecar_message_sync(stream)["type"] == "done"
                        else:
                            assert not select.select([peer], [], [], .1)[0]
                assert len(requests) == 2 + int(bound)
                observation = requests[-1]["messages"][-1]
                assert observation["role"] == "user"
                body = _message_texts({"messages": [observation]})
                assert body.count("<bunshin_triage_event>") == 1
                assert "Missing router fixture?" in body and "module:router" in body
    finally:
        server.shutdown()
        server.server_close()
