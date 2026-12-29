"""Dreaming human controls through the installed resident and private socket."""
import json
import shutil

import pytest
from pathlib import Path
import sqlite3
import tempfile

from pal.execution import native_tool_facet as facet
from tests import native_facet_calls as fixture_calls
from tests.isolated_demo.developer.test_native_active_tools import _send_socket_turn, _start_model_server, _text_reply
from tests.isolated_demo.developer.test_native_bundle_deployment import _insert_endpoint
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.native_service_fixture import installed_services
from tests.native_dreaming_fixture import attempt_image, dreaming_image  # noqa: F401


ORACLE = """
import json, sys
from pathlib import Path
from pal.memory.dreaming.service import DreamingService
from pal.memory.dreaming.contracts import DreamingConfig
from pal.memory.storage import MemoryStorage
root = Path(sys.argv[1])
storage = MemoryStorage(root, read_only=True)
service = DreamingService(storage=storage, provider=None, llm=None, config=DreamingConfig.load(root, storage=storage))
print(json.dumps([service.status(), service.status("missing"), service.status()["current_configuration"]]))
"""


def test_dreaming_requires_installed_control_binding(tmp_path):
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({
        "modules": ["pal.plugins_builtin.dreaming.native_tools"],
    }))
    assert facet.open_tool_facet(str(tmp_path)) == 1
    for candidate in (("dreaming", "1.0.0", True, (), False), ("dreaming", "1.0.1", True, (), True)):
        assert facet.open_installed_tool_facet(str(tmp_path), "", (candidate,)) == 1


def test_dreaming_installed_controls():
    requests = []

    def respond(request):
        requests.append(request)
        return _text_reply("unexpected", "unexpected")

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            def add_review_endpoint(root, db):
                _insert_endpoint(db, url, "mirror")

            with installed_services(root, url, "dreaming", memory=True, public_cli=True, channel_fixture=add_review_endpoint):
                def send(text):
                    frames = _send_socket_turn(root / "pal.sock", "/dreaming " + text, "inspect-" + text.replace(" ", "-"))
                    return "".join(f.get("text", "") for f in frames) or str(frames)

                expected = _legacy(root, ORACLE, {})
                for command, value in zip(("status", "report missing", "config"), expected, strict=True):
                    actual = send(command)
                    assert actual == json.dumps(value, indent=2, ensure_ascii=False), actual
                assert json.loads(send("resume missing")) == {"status": "not_found", "run_id": "missing"}
                assert "Invalid dreaming configuration" in send('configure {"retention_days": 1}')
                assert "Unknown or disabled" in send('configure {"endpoint_id": "missing"}')
                assert "Invalid dreaming configuration" in send('configure [1]')
                assert json.loads(send("config")) == expected[2]
                changed = json.loads(send('configure {"endpoint_id": "fixture-offline", "neighbors": 9}'))
                assert changed["current_configuration"] == {**expected[2], "endpoint_id": "fixture-offline", "neighbors": 9}
                # A disk-only edit does not publish a new model catalogue.
                with sqlite3.connect(root / "pal.sqlite3") as db:
                    _insert_endpoint(db, url, "unpublished")
                assert "Unknown or disabled" in send('configure {"review_endpoint_id": "unpublished-offline"}')
                assert json.loads(send("config")) == changed["current_configuration"]
                with sqlite3.connect(root / "pal.sqlite3") as db:
                    db.execute("DELETE FROM llm_endpoints WHERE endpoint_id='unpublished-offline'")
                shared = json.loads(send('configure {"review_endpoint_id":"fixture-offline"}'))
                assert shared["current_configuration"]["review_endpoint_id"] == "fixture-offline"
                split = json.loads(send('configure {"review_endpoint_id":"mirror-offline"}'))
                assert split["current_configuration"]["review_endpoint_id"] == "mirror-offline"
                enabled = json.loads(send("enable"))
                assert enabled["enabled"] and enabled["next_due"] and enabled["scheduler_ready"] is True
                assert json.loads(send("disable"))["next_due"] is None
                with sqlite3.connect(root / "memory/archive.sqlite3") as db:
                    assert db.execute("SELECT count(*) FROM dreaming_runs").fetchone() == (0,)
            with sqlite3.connect(root / "memory/archive.sqlite3") as db:
                db.execute("INSERT INTO dreaming_runs(run_id,status,source_generation,report_json,created_at,updated_at) "
                           "VALUES(?,?,?,?,?,?)", ("done", "completed", "initial", '{"note":"已完成"}', "a", "b"))
            with (root / "config.toml").open("a") as stream:
                stream.write("\n[memory.dreaming]\nneighbors=23\n")
            with installed_services(root, url, "dreaming", memory=True, public_cli=True, restart=True):
                expected = _legacy(root, ORACLE, {})
                assert expected[2]["neighbors"] == 9
                assert send("report done") == json.dumps(expected[0], indent=2, ensure_ascii=False)
                assert send("config") == json.dumps(expected[2], indent=2, ensure_ascii=False)
            with sqlite3.connect(root / "memory/archive.sqlite3") as db:
                db.execute("INSERT INTO dreaming_runs(run_id,status,source_generation,report_json,created_at,updated_at) "
                           "VALUES(?,?,?,?,?,?)", ("incomplete", "refining", "initial", '{"processed_groups":1}', "c", "d"))
            with installed_services(root, url, "dreaming", memory=True, public_cli=True, restart=True):
                interrupted = json.loads(send("report incomplete"))
                assert interrupted["status"] == "failed" and interrupted["generation_id"] == "initial"
                report = interrupted["report"]
                assert report["processed_groups"] == 1 and report["failure_reminder"] == {"scheduled": False}
                assert json.loads(Path(report["failure_log"]).read_text())["report"] == report
                assert json.loads(send("report done"))["status"] == "completed"
            assert not requests
    finally:
        server.shutdown()
        server.server_close()


def test_dreaming_generation_has_no_model_tools(tmp_path, dreaming_image):
    from pal.memory.storage import MemoryStorage
    MemoryStorage(tmp_path).create_initial()
    with sqlite3.connect(tmp_path / "pal.sqlite3") as db:
        db.execute("CREATE TABLE pal_runtime_settings(setting_key TEXT, setting_value TEXT)")
    module = "pal.plugins_builtin.dreaming.native_tools"
    (tmp_path / "config").mkdir()
    (tmp_path / "config/native_tool_providers.json").write_text(json.dumps({"modules": [module]}))
    root = str(tmp_path)
    assert facet.open_installed_tool_facet(root, "", (("dreaming", "1.0.0", True, (), True),)) == 0
    try:
        assert json.loads(facet.describe_tool_facet(root))["tools"] == []
        for generation, attached in enumerate((False, True), start=2):
            table = json.loads(fixture_calls.stage_tool_generation(root, generation - 1, generation, module, attached))
            assert table.get("tools") == [], table
            assert [item["owner"] for item in table.get("controls", [])] == (["dreaming"] if attached else [])
            assert fixture_calls.release_tool_generation(root, generation - 1) == 0
    finally:
        assert facet.close_tool_facet(root) == 0


SCHEDULE_ORACLE = """
import json, sys
from datetime import datetime, timezone
from pathlib import Path
from pal.memory.dreaming import runtime
from pal.memory.dreaming.service import DreamingService
from pal.memory.dreaming.contracts import DreamingConfig
from pal.memory.storage import MemoryStorage
class Clock(datetime):
    @classmethod
    def now(cls, tz):
        return cls(2031, 1, 4, 3, 0, tzinfo=timezone.utc)
runtime.datetime = Clock
root = Path(sys.argv[1])
storage = MemoryStorage(root)
storage.create_initial()
service = DreamingService(storage=storage, provider=None, llm=None, config=DreamingConfig.load(root, storage=storage))
source = runtime.DreamingEventSource(service)
with storage.connection(write=True) as db:
    db.execute("INSERT OR REPLACE INTO memory_settings VALUES('dreaming_next_due', '2031-01-01T03:00:00+00:00')")
assert source.prepare(None)
source.drain(None)
with storage.connection() as db:
    slot, generation, config = db.execute("SELECT slot, source_generation, config_json FROM dreaming_runs").fetchone()
print(json.dumps([slot, generation, json.loads(config), source.due.isoformat()]))
"""


def test_dreaming_coalesces_slots_atomically(tmp_path, attempt_image):
    from datetime import datetime, timezone
    import pytest
    from pal.memory.dreaming.catalog import DreamingCatalog
    from pal.memory.storage import MemoryStorage

    root = tmp_path / "native"
    for directory in (tmp_path / "legacy", root):
        directory.mkdir()
        (directory / "config.toml").write_text('[memory.dreaming]\nenabled=true\ntimezone="UTC"\ncron="0 3 * * *"\n')
    expected = _legacy(tmp_path / "legacy", SCHEDULE_ORACLE, {})
    storage = MemoryStorage(root)
    storage.create_initial()
    catalog = DreamingCatalog(root, attempts=attempt_image)
    due = "2031-01-01T03:00:00+00:00"
    now = datetime(2031, 1, 4, 3, tzinfo=timezone.utc)
    with storage.connection(write=True) as db:
        db.execute("UPDATE memory_settings SET value=? WHERE key='dreaming_next_due'", (due,))
        db.execute("CREATE TRIGGER fail_due BEFORE INSERT ON memory_settings WHEN new.key='dreaming_next_due' "
                   "BEGIN SELECT RAISE(ABORT, 'deadline refused'); END")
    with pytest.raises(sqlite3.IntegrityError, match="deadline refused"):
        catalog.claim_due(now)
    with pytest.raises(sqlite3.IntegrityError, match="deadline refused"):
        catalog.configure({"cron": "0 4 * * *"})
    status = catalog.inspect("status")
    assert status["status"] == "idle" and status["next_due"] == due
    assert status["current_configuration"]["cron"] == "0 3 * * *"
    with storage.connection(write=True) as db:
        db.execute("DROP TRIGGER fail_due")
    stale = {**catalog.inspect("config"), "neighbors": 42}
    assert catalog.claim_due(now, expected=stale).run_id is None
    assert catalog.schedule()[1].isoformat() == due
    receipt = DreamingCatalog(root, attempts=attempt_image).claim_due(now)
    assert receipt.run_id and catalog.claim_due(now).run_id is None
    with storage.connection() as db:
        (slot, generation, config), = db.execute("SELECT slot, source_generation, config_json FROM dreaming_runs")
        assert [slot, generation, json.loads(config), receipt.due.isoformat()] == expected
    assert catalog.configure({"enabled": False}, active_run_id=receipt.run_id)["status"] == "scheduled"
    disabled = catalog.configure({"enabled": False})
    assert disabled["report"] == {"outcome": "not_started", "reason": "automatic_schedule_disabled"}
    assert catalog.claim_due(now).due is None
    with storage.connection(write=True) as db:
        db.execute("UPDATE generation_bindings SET provider_id='replacement'")
    with pytest.raises(RuntimeError, match="committed sqlite_vec_l3"):
        catalog.configure({"enabled": True})


def test_dreaming_failure_projection_keeps_durable_catalogue(tmp_path, attempt_image):
    from pal.memory.dreaming.catalog import DreamingCatalog
    from pal.memory.storage import MemoryStorage

    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    catalog = DreamingCatalog(tmp_path, attempts=attempt_image)
    with storage.connection(write=True) as db:
        db.execute("INSERT INTO dreaming_runs(run_id,status,created_at,updated_at) VALUES('../outside','sleeping','a','b')")
    catalog.recover_interrupted()
    status = catalog.inspect("status")
    assert status["status"] == "failed" and "failure_log_error" in status["report"]
    assert status["report"]["failure_log"] == str(storage.catalog_path)
    assert not (tmp_path / "memory/outside").exists()
    catalog.recover_interrupted()
    assert catalog.inspect("status") == status


def _merge_reply(req, number):
    from tests.isolated_demo.developer.test_native_active_tools import _message_texts

    payload = json.loads(_message_texts({"messages": req["messages"][-1:]}))
    if "candidate" in payload:
        result = {"approved": True, "issues": []}
    else:
        result = {"clusters": []}
        for cluster in payload["clusters"]:
            refs = [doc["document_id"] for doc in cluster["members"]]
            result["clusters"].append({"cluster_id": cluster["cluster_id"], "keep_refs": [], "notes": [],
                "merges": [{"source_refs": refs, "reason": "Same preference and scope", "entry": {
                    "title": "Explicit APIs", "summary": "Prefer explicit APIs",
                    "topics": ["API"], "search_text": "explicit API interfaces"}}]})
    return _text_reply("preview-" + str(number), json.dumps(result))


def test_installed_dreaming_preview():
    from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED, _index_rows

    requests = []

    def respond(req):
        requests.append(req)
        if len(requests) > 2:
            return {"error": {"message": "preview fixture failed", "type": "server_error"}}
        return _merge_reply(req, len(requests))

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)

            def endpoints(root, db):
                _insert_endpoint(db, url, "review")
                db.execute("UPDATE llm_endpoints SET context_window=65536, max_output_tokens=16384")
                _legacy(root, SEED.replace("['first','second']", "['apis','interfaces']").replace(
                    "search_text=name", "search_text='explicit API interfaces', topics=['API']"), {})

            with installed_services(root, url, "dreaming", memory=True, public_cli=True, channel_fixture=endpoints) as proc:
                def documents():
                    from contextlib import closing
                    from pal.memory.storage import MemoryStorage
                    source = MemoryStorage(root, read_only=True)
                    with closing(source.open(read_only=True)) as repo:
                        return source.current(), [repo.get_document(row["document_id"]) for row in repo.list_projection_rows()]

                original = documents()
                before = _index_rows(root)
                config = _send_socket_turn(root / "pal.sock", '/dreaming configure {"review_endpoint_id":"review-offline"}', "configure")
                assert "review-offline" in str(config), config
                frames = _send_socket_turn(root / "pal.sock", "/dreaming start --dry-run", "preview")
                body = "".join(f.get("text", "") for f in frames)
                assert body.startswith("{"), (frames, len(requests), proc.poll())
                result = json.loads(body)
                assert result["dry_run"] and result["report"]["merged_groups"] == 1, result
                assert result["report"]["usage"]["calls"] == len(requests) == 2
                assert all(not r.get("tools") for r in requests)
                assert result["report"]["endpoints"] == {"merge": "fixture-offline", "review": "review-offline"}
                assert json.loads(Path(result["report_path"]).read_text()) == result
                change, = json.loads(Path(result["comparison_path"]).read_text())["changes"]
                assert len(change["before"]) == 2 and change["after"]["title"] == "Explicit APIs"
                assert documents() == original and _index_rows(root) == before
                failed = _send_socket_turn(root / "pal.sock", "/dreaming start --dry-run", "failure")
                assert failed[-1]["type"] == "error" and "Plugin text invocation failed" in failed[-1]["error_text"], failed
                assert len(requests) == 3
                assert documents() == original and _index_rows(root) == before
                assert "idle" in str(_send_socket_turn(root / "pal.sock", "/dreaming status", "after-preview"))
    finally:
        server.shutdown()
        server.server_close()


def test_dreaming_manual_reservation_and_resume(tmp_path, attempt_image):
    from pal.memory.dreaming.catalog import DreamingCatalog
    from pal.memory.storage import MemoryStorage

    MemoryStorage(tmp_path).create_initial()
    catalog = DreamingCatalog(tmp_path, attempts=attempt_image)
    assert catalog.reserve_manual(resume=True, run_id="missing") == {"status": "not_found", "run_id": "missing"}
    reservation = catalog.reserve_manual()
    run = reservation["run_id"]
    assert reservation["status"] == "reserved"
    assert catalog.reserve_manual() == {"status": "running", "run_id": run}
    assert catalog.reserve_manual(resume=True) == {"status": "running", "run_id": run}
    first = catalog.scheduled_input(run)
    catalog.configure({"neighbors": 8})
    assert catalog.scheduled_input(run) == first
    status = catalog.inspect("status")
    assert status["active_run_id"] == run and status["active_configuration"] == json.loads(first.captured)
    catalog.preparation_failed(first, RuntimeError("provider refused"))
    assert "provider refused" in catalog.inspect("status", run)["report"]["error"]
    assert catalog.reserve_manual(resume=True) == reservation
    second = catalog.scheduled_input(run)
    assert first != second and json.loads(second.captured)["neighbors"] == 8
    catalog.preparation_failed(first, RuntimeError("stale failure"))
    assert catalog.scheduled_input(run) == second
    with pytest.raises(RuntimeError, match="changed before handoff"):
        catalog.record_review(first, '{"outcome":"no_changes"}')
    with pytest.raises(RuntimeError, match="changed before handoff"):
        catalog.record_review(second, json.dumps({"outcome": "merged", "review_attempt": first.updated_at}))
    assert catalog.scheduled_input(run) == second
    catalog.record_review(second, '{"outcome":"no_changes"}')
    catalog.preparation_failed(first, RuntimeError("stale failure"))
    assert catalog.reserve_manual(resume=True, run_id=run)["status"] == "completed"
    assert catalog.reserve_manual()["run_id"] != run


def test_installed_dreaming_publication():
    import time
    from pal.memory.storage import MemoryStorage

    calls = []

    def respond(req):
        if "input" in req:
            return {"embeddings": [[1., 2., 3.] for _ in req["input"]]}
        calls.append(req)
        if len(calls) == 1:
            return {"error": {"message": "review fixture failed", "type": "server_error"}}
        return _merge_reply(req, len(calls))

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)

            def endpoints(root, db):
                with (root / "config.toml").open("a") as stream:
                    stream.write(f'\n[memory]\nembedding_ollama_local_base_url="http://127.0.0.1:{server.server_port}"\n')
                db.execute("UPDATE llm_endpoints SET context_window=65536, max_output_tokens=16384")

            with installed_services(root, url, "dreaming", memory=True, public_cli=True, channel_fixture=endpoints) as proc:
                storage = MemoryStorage(root, read_only=True)

                def send(command):
                    frames = _send_socket_turn(root / "pal.sock", "/dreaming " + command, command.replace(" ", "-"))
                    body = "".join(f.get("text", "") for f in frames)
                    assert body.startswith("{"), (frames, proc.poll())
                    return json.loads(body)

                def terminal(run):
                    deadline = time.monotonic() + 12
                    while time.monotonic() < deadline:
                        with storage.connection() as db:
                            row = db.execute("SELECT status,report_json FROM dreaming_runs WHERE run_id=?", (run,)).fetchone()
                        if row and row[0] in ("failed", "completed"):
                            return row[0], json.loads(row[1])
                        time.sleep(.05)
                    raise AssertionError((tuple(row) if row else None, len(calls), proc.poll()))

                launched = send("start")
                assert launched["status"] == "started"
                run = launched["run_id"]
                status, report = terminal(run)
                assert status == "failed" and len(calls) == 1, report
                assert storage.current() == "initial"
                assert send("resume " + run) == launched
                status, report = terminal(run)
                assert status == "completed" and report["merged_groups"] == 1, report
                assert storage.current() == report["generation_id"] != "initial"
                assert send("report " + run)["status"] == "completed"
                assert send("resume")["status"] == "completed"
                assert len(calls) == 3 and all(not req.get("tools") for req in calls)
    finally:
        server.shutdown()
        server.server_close()


def test_dreaming_handoff_failure_matches_exact_attempt(tmp_path, attempt_image):
    from pal.memory.dreaming.catalog import DreamingCatalog
    from pal.memory.storage import MemoryStorage

    MemoryStorage(tmp_path).create_initial()
    catalog = DreamingCatalog(tmp_path, attempts=attempt_image)
    run = catalog.reserve_manual()["run_id"]
    first = catalog.scheduled_input(run)
    catalog.handoff_failed(run, first.source, first.updated_at, "admission refused")
    assert catalog.inspect("status", run)["report"]["error"] == "admission refused"
    assert catalog.reserve_manual(resume=True)["run_id"] == run
    current = catalog.scheduled_input(run)
    catalog.record_review(current, json.dumps({"outcome": "merged", "review_attempt": current.updated_at}))
    catalog.handoff_failed(run, first.source, first.updated_at, "stale")
    assert catalog.inspect("status", run)["status"] == "publishing"
    catalog.handoff_failed(run, current.source, current.updated_at, "publication refused")
    assert catalog.inspect("status", run)["report"]["error"] == "publication refused"


def test_installed_dreaming_wakes_without_proactive(attempt_image):
    import time
    from pal.memory.dreaming.catalog import DreamingCatalog
    from pal.memory.storage import MemoryStorage

    calls = []

    def respond(req):
        if "input" in req:
            return {"embeddings": [[1., 2., 3.] for _ in req["input"]]}
        calls.append(req)
        return _merge_reply(req, len(calls))

    server, url = _start_model_server(respond)
    try:
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)

            def configure(root, db):
                with (root / "config.toml").open("a") as stream:
                    stream.write(f'\n[memory]\nembedding_ollama_local_base_url="http://127.0.0.1:{server.server_port}"\n')
                db.execute("UPDATE llm_endpoints SET context_window=65536, max_output_tokens=16384")

            with installed_services(root, url, "dreaming", memory=True, public_cli=True, channel_fixture=configure):
                result = _send_socket_turn(root / "pal.sock", "/dreaming enable")
                assert "scheduler_ready" in str(result), result
            catalog = DreamingCatalog(root, attempts=attempt_image)
            with MemoryStorage(root).connection(write=True) as db:
                db.execute("UPDATE memory_settings SET value='2020-01-01T00:00:00+00:00' WHERE key='dreaming_next_due'")
            with installed_services(root, url, "dreaming", memory=True, public_cli=True, restart=True) as proc:
                end = time.monotonic() + 12
                while time.monotonic() < end:
                    status = catalog.inspect("status")
                    if status["status"] in ("completed", "failed"):
                        break
                    time.sleep(.05)
                assert status["status"] == "completed", (status, len(calls), proc.poll())
                assert status["report"]["merged_groups"] == 1 and len(calls) == 2
                assert MemoryStorage(root, read_only=True).current() == status["report"]["generation_id"]
                assert status["next_due"] > "2020-01-01"
            with installed_services(root, url, "dreaming", memory=True, public_cli=True, restart=True):
                assert "completed" in str(_send_socket_turn(root / "pal.sock", "/dreaming status"))
                with MemoryStorage(root).connection() as db:
                    assert db.execute("SELECT count(*) FROM dreaming_runs WHERE slot IS NOT NULL").fetchone()[0] == 1
                assert len(calls) == 2
    finally:
        server.shutdown()
        server.server_close()


def test_dreaming_image_holds_credit_until_final_plan_release(dreaming_image):
    factory, _ = dreaming_image
    image = factory()
    plans = [image.open_plan(), image.open_plan()]
    for plan in plans:
        with pytest.raises(RuntimeError, match="busy"):
            image.close()
        assert plan(None) is None
        assert plan(None) is None
        with pytest.raises(RuntimeError, match="retired"):
            plan("{}")
    image.close()
    with pytest.raises(RuntimeError, match="retired"):
        image.open_plan()


def test_dreaming_image_lifetime(dreaming_image):
    from pal.memory.dreaming.clustering import Cluster
    factory, target = dreaming_image
    image = factory()
    peer = factory()
    maps = Path("/proc/self/maps")
    path = str(target / "dreaming.so")
    if maps.exists():
        assert path in maps.read_text()
    single = Cluster("c", "fact", (dict(document_id="x", document_kind="fact", scope="global"),))
    image.close()
    with pytest.raises(RuntimeError, match="retired"):
        image.classify(single)
    assert peer.classify(single) == "No duplicate candidate in this group"
    peer.close()
    if maps.exists():
        assert path not in maps.read_text()
    (target / "dreaming.so").unlink()
    with pytest.raises(ImportError, match="Missing"):
        factory()
    shutil.copyfile(target / "_pal_dreaming.so", target / "dreaming.so")
    with pytest.raises(ImportError, match="Incompatible"):
        factory()


def test_dreaming_image_matches_legacy_merge_rules(tmp_path, dreaming_image):
    from pal.memory.dreaming.clustering import Cluster
    from pal.memory.dreaming.contracts import ClusterResult
    factory, _ = dreaming_image
    cases = []
    for operation in ("case", "fact", "event", "canonical", "star", "scope", "task", "duplicate",
                      "unassigned", "reference", "fact_star", "cluster", "blank", "missing"):
        kind = "fact" if operation.startswith("fact") else "case"
        left = dict(document_id="a", document_kind=kind, scope="global", canonical_key="key",
                    payload=dict(event_id="id", action_text="data"))
        right = dict(left, document_id="b", payload=dict(source_event_id="id"))
        if operation == "event":
            right["payload"]["event_id"] = "other"
        if operation == "missing":
            right["payload"] = {}
        if operation == "blank":
            right["payload"]["event_id"] = "　"
        if operation == "canonical":
            right["canonical_key"] = "other"
        if operation == "scope":
            right["scope"] = "other"
        if operation == "task":
            right["task_id"] = "other"
        entry = dict(title="t", summary="s", search_text="s", topics=[],
                     action_text={"star": "　", "fact": ""}.get(operation, "action"))
        merge = dict(source_refs=["a", "z" if operation == "reference" else "b"], entry=entry, reason="duplicate")
        result = dict(cluster_id="other" if operation == "cluster" else "c",
                      keep_refs=["a"] if operation == "duplicate" else [],
                      merges=[] if operation == "unassigned" else [merge])
        cases.append([dict(cluster_id="c", kind=kind, members=[left, right]), result])
    oracle = _legacy(tmp_path, """
import json, sys
from pal.memory.dreaming.clustering import Cluster
from pal.memory.dreaming.contracts import ClusterResult
from pal.memory.dreaming.pipeline import validate_result
answers = []
for cluster, result in json.load(sys.stdin):
    try:
        validate_result(Cluster(**cluster), ClusterResult(**result))
        answers.append(None)
    except ValueError as error:
        answers.append(str(error))
print(json.dumps(answers))
""", cases)
    assert oracle[:2] == [None, None] and all(oracle[2:])
    image = factory()
    try:
        for (raw, value), expected in zip(cases, oracle, strict=True):
            cluster = Cluster(**raw)
            assert bool(image.classify(cluster)) == (raw["kind"] == "case" and
                raw["members"][1]["payload"].get("event_id", raw["members"][1]["payload"].get("source_event_id")) != "id")
            try:
                image.validate(cluster, ClusterResult(**value))
            except ValueError as error:
                assert str(error) == expected
            else:
                assert expected is None
    finally:
        image.close()


def test_dreaming_native_neighborhood_and_tree_oracle(tmp_path, dreaming_image):
    factory, _ = dreaming_image
    docs = {ref: {"document_id": ref, "document_kind": "fact", "use_count": count,
                  "topics": [ref], "search_text": ref, "scope": "global", "content_revision": 1, "title": ref, "summary": ref}
            for count, ref in enumerate("abcdefghi记")}
    edges = {"a": list("bcdefghi"), "f": list("aeg"), "h": ["a"], "i": ["a"]}
    changes = [{"source_refs": ["b", "a"], "new_ref": "继任"}]
    expected = _legacy(tmp_path, """
import sys,json
from types import SimpleNamespace
from pal.memory.dreaming import clustering as c
docs, edges, changes = json.load(sys.stdin)
class Repo:
    Embedding = SimpleNamespace(select=lambda:SimpleNamespace(where=lambda _:[]), index_status=None)
    def get_document(self, ref): return docs.get(ref)
    def list_projection_rows(self): return docs.values()
    def list_fts_term_candidates(self,terms,limit): return []
    def list_topic_candidates(self,topics,limit): return edges.get(topics[0],[])
repo = Repo()
c.jieba_search_terms = lambda text: []
def describe(nodes):
    return [[node.cluster_id, [d["document_id"] for d in node.members],
            [d["document_id"] for d in node.references]] for node in nodes]
groups = c.discover_clusters(repo, SimpleNamespace(neighbors=16,max_group_members=5))
result = [describe(groups)]
tree = c.MergeTree(groups)
docs["继任"] = {"document_id":"继任"}
while tree.clusters():
    result.append(describe(tree.clusters()))
    tree.advance(repo,changes)
    changes = []
print(json.dumps(result))
""", [docs, edges, changes])

    def describe(nodes):
        return [[node.cluster_id, [d["document_id"] for d in node.members],
                 [d["document_id"] for d in node.references]] for node in nodes]

    image = factory()
    try:
        neighbors = {ref: edges.get(ref, []) for ref in docs}
        groups = image.seed(docs, neighbors, lambda *_: False, 5)
        actual = [describe(groups)]
        from types import SimpleNamespace

        seed_doc = docs["a"]
        frame, batch = image.frontier(groups, docs, preview=True)
        assert frame["input_records"] == len(docs)
        while batch:
            actual.append(describe(batch))
            results = [SimpleNamespace(cluster_id=node.cluster_id, notes=[], merges=[]) for node in batch]
            if changes:
                first = next(index for index, node in enumerate(batch)
                             if {doc["document_id"] for doc in node.members} == {"a", "b"})
                results[first].merges.append(SimpleNamespace(source_refs=["b", "a"]))
                results[first].notes.append("paired")
                with pytest.raises(RuntimeError, match="lost a source"):
                    image.frontier(groups, docs, preview=True, prior=frame, results=results, replacements=changes)
                del docs["a"], docs["b"]
                docs["继任"] = {"document_id": "继任"}
            frame, batch = image.frontier(groups, docs, preview=True, prior=frame,
                                          results=results, replacements=changes)
            changes = []
        assert frame["notes"] == [{"cluster_id": actual[1][first][0], "notes": ["paired"], "level": 1}]
        assert frame["outcome"] == "preview" and frame["merged_groups"] == 1
        assert actual == expected
        with pytest.raises(ValueError, match="invalid Dreaming"):
            image.seed({"a": seed_doc}, {"a": ["missing"]}, lambda *_: False, 5)
    finally:
        image.close()


@pytest.mark.parametrize("kind", ["fact", "case"])
def test_dreaming_image_projects_exact_reviewed_write(tmp_path, dreaming_image, kind):
    from dataclasses import asdict
    from pal.memory.dreaming.clustering import Cluster
    from pal.memory.dreaming.contracts import ClusterResult
    docs = [dict(document_id=ref, document_kind=kind, scope="task", task_id="task",
                 content_revision=revision, canonical_key=key, search_text=text, topics=["甲", "b"],
                 payload={"source_event_id": "原始", "data": [ref, 1]})
            for ref, revision, key, text in (("a", 1, None, "original"), ("b", 4, "key", "summary"))]
    cluster = Cluster("pair", kind, tuple(docs))
    result = ClusterResult(cluster_id="pair", keep_refs=[], merges=[dict(
        source_refs=["a", "b"], reason="duplicate",
        entry=dict(title="merged", summary="summary", search_text="summary", topics=["甲", "a"]))])
    factory, _ = dreaming_image
    image = factory()
    try:
        enriched = image.enrich(cluster, result)
        assert enriched.merges[0].entry.search_text == "summary\noriginal"
        assert enriched.merges[0].entry.topics == ["a", "b", "甲"]
        expected = _legacy(tmp_path, """
import sys, json, contextlib, dataclasses
from types import SimpleNamespace
from pal.memory.dreaming import pipeline as pipeline
from pal.memory.dreaming.clustering import Cluster
from pal.memory.dreaming.contracts import ClusterResult
cluster, result = json.load(sys.stdin)
docs = {d["document_id"]: d for d in cluster["members"]}
repo = SimpleNamespace(write_transaction=contextlib.nullcontext, get_document=docs.get)
def capture(provider, request, *, revision):
    print(json.dumps([dataclasses.asdict(request),revision]))
    return SimpleNamespace(document_id="new")
pipeline._insert = capture
pipeline.retire_document = lambda *a, **k: None
pipeline.apply_merges(SimpleNamespace(repository=repo),[Cluster(**cluster)],[ClusterResult(**result)])
""", [asdict(cluster), enriched.model_dump()])
        [(request, revision)] = image.writes(cluster, enriched)
        assert [asdict(request), revision] == expected
        docs[1]["content_revision"] = 2**63 - 1
        with pytest.raises(ValueError, match="source revision"):
            image.writes(cluster, enriched)
    finally:
        image.close()


def test_dreaming_native_cache_atomicity_and_tombstones(tmp_path, dreaming_image):
    from pal.memory.storage import MemoryStorage
    from pal.memory.dreaming.clustering import Cluster, pair_fingerprint
    from pal.memory.dreaming.pipeline import keep_result
    from pal.memory.mutations import content_hash
    factory, _ = dreaming_image
    image = factory()
    source = MemoryStorage(tmp_path / "source")
    storage = MemoryStorage(tmp_path / "preview")
    source.initialize()
    storage.initialize()
    storage.deletion_source = source
    docs = tuple(dict(document_id=ref, document_kind="fact", scope="system", search_text=ref, title=ref,
                      content_revision=2, summary=ref, payload={"value": 1e-7}) for ref in ["星", "a", "b"])
    cluster = Cluster("test", "fact", docs[:2], docs[2:])
    result = keep_result(cluster, "中文")
    try:
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER reject_pair BEFORE INSERT ON dreaming_pairs BEGIN SELECT RAISE(ABORT,'pair'); END")
        with pytest.raises(RuntimeError, match="transaction failed"):
            image.save(storage, "a", "scope", cluster, result, {"no_changes": True})
        assert image.lookup(storage, "a", cluster) is None
        with storage.connection(write=True) as db:
            db.execute("DROP TRIGGER reject_pair")
        assert image.save(storage, "a", "scope", cluster, result, {"no_changes": True})
        assert image.lookup(storage, "a", cluster) == result
        with storage.connection(write=True) as db:
            assert tuple(db.execute("SELECT * FROM dreaming_pairs").fetchone()) == (
                "a", "星", "scope", pair_fingerprint(*docs[:2]))
            binding = json.loads(db.execute("SELECT review_json FROM dreaming_batches").fetchone()[0])
            assert binding["output_hash"] == content_hash(result.model_dump())
            db.execute("UPDATE dreaming_batches SET result_json='{}'")
        assert image.lookup(storage, "a", cluster) is None
        assert image.save(storage, "oversized", "skip", cluster, result, {"oversized": True})
        with storage.connection() as db:
            assert db.execute("SELECT count(*) FROM dreaming_pairs").fetchone()[0] == 1
        with source.connection(write=True) as db:
            db.execute("INSERT INTO deleted_memories VALUES('b','now')")
        assert not image.save(storage, "deleted", "scope", cluster, result, {"no_changes": True})
        assert image.lookup(storage, "deleted", cluster) is None
    finally:
        image.close()


def test_dreaming_discovery_matches_pinned_hybrid_index(tmp_path, dreaming_image):
    from contextlib import closing
    from pal.memory.storage import MemoryStorage
    from pal.memory.dreaming.contracts import DreamingConfig
    from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED

    root = tmp_path / "private"
    root.mkdir()
    _legacy(root, SEED.split("for name in")[0] + """
from pal.memory.repository import serialize_vector
for i, text in enumerate(["接口 规范", "API 接口", "接口 测试", "测试 API", "测试规范", "其他"]):
    result = provider.commit(L3CommitRequest(kind='fact', title=str(i), summary=text, search_text=text,
        topics=["test" if i%2 else "API"], payload={"example":1e-7}))
    assert result.status == 'ok'
repo = provider.repository
for i,(key,) in enumerate(repo.database.execute_sql("SELECT embedding_id FROM memory_embeddings ORDER BY document_id").fetchall()):
    repo.upsert_vector_blob(embedding_id=key, vector_blob=serialize_vector([float(i),1.]), dimension=2,
                            profile=provider.migration_identity)
    repo.mark_embedding_ready(embedding_id=key, norm=1.)
provider.close()
print("true")
""", {})
    oracle = """
from pal.memory.storage import MemoryStorage
from pal.memory.dreaming.clustering import discover_clusters
from pal.memory.dreaming.contracts import DreamingConfig
import json,sys
from pathlib import Path
storage = MemoryStorage(Path(sys.argv[1]))
repo = storage.open()
groups = discover_clusters(repo,DreamingConfig(neighbors=2,max_group_members=3),storage=storage,review_scope="v1")
with storage.connection() as db:
    print(json.dumps([[[g.cluster_id,[d["document_id"] for d in g.members],[d["document_id"] for d in g.references]]
                       for g in groups], {ref:[key,json.loads(hits)] for ref,key,hits in db.execute("SELECT * FROM dreaming_neighbors")}]))
repo.close()
"""
    storage = MemoryStorage(root)
    factory, _ = dreaming_image
    image = factory()
    try:
        with closing(storage.open()) as repo:
            for iteration in range(3):
                if iteration == 2:
                    repo.database.execute_sql("UPDATE memory_facts SET summary='changed',content_revision=2 WHERE title='1'")
                with storage.connection() as db:
                    before = list(db.execute("SELECT * FROM dreaming_neighbors"))
                expected = _legacy(root, oracle, {})
                with storage.connection(write=True) as db:
                    db.execute("DELETE FROM dreaming_neighbors")
                    db.executemany("INSERT INTO dreaming_neighbors VALUES(?,?,?)", before)
                docs = {row["document_id"]: repo.get_document(row["document_id"]) for row in repo.list_projection_rows()}
                groups = image.discover(storage, repo.generation_id, docs, DreamingConfig(neighbors=2, max_group_members=3), "v1")
                with storage.connection() as db:
                    actual = {ref: [key, json.loads(hits)] for ref, key, hits in db.execute("SELECT * FROM dreaming_neighbors")}
                assert actual == expected[1]
                assert [[g.cluster_id, [d["document_id"] for d in g.members],
                         [d["document_id"] for d in g.references]] for g in groups] == expected[0]
    finally:
        image.close()


def test_dreaming_merge_atomic_revision_and_private_boundary(tmp_path, attempt_image):
    from contextlib import closing
    from pal.memory.storage import MemoryStorage
    from pal.memory.dreaming.clustering import Cluster
    from pal.memory.dreaming.contracts import ClusterResult
    from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED

    _legacy(tmp_path, SEED.replace("['first','second']", "['first','second','third','fourth']"), {})
    storage = MemoryStorage(tmp_path)
    with closing(storage.open(read_only=True)) as reader:
        rows = [reader.get_document(row["document_id"]) for row in reader.list_projection_rows()]
        workspace = storage.candidate(reader)
    with closing(workspace) as repo:
        before = [repo.get_document(row["document_id"]) for row in rows]
        clusters = []
        results = []
        for offset in (0, 2):
            group = Cluster(str(offset), "fact", tuple(rows[offset:offset + 2]))
            clusters.append(group)
            results.append(ClusterResult(cluster_id=group.cluster_id, keep_refs=[], merges=[{
                "source_refs": [doc["document_id"] for doc in group.members],
                "entry": dict(title="合并", summary="摘要", search_text=f"词条 {offset}", topics=["重复"]),
                "reason": "duplicate",
            }]))
        with pytest.raises(RuntimeError, match="private merge unconfirmed"):
            attempt_image.merge(tmp_path, storage.current(), clusters, results)

        rows[-1]["content_revision"] += 1
        with pytest.raises(RuntimeError, match="private merge unconfirmed"):
            attempt_image.merge(tmp_path, repo.generation_id, clusters, results)
        rows[-1]["content_revision"] -= 1
        assert len(repo.list_projection_rows()) == 4
        assert not list(repo.database.execute_sql("SELECT * FROM memory_revisions"))
        assert [repo.get_document(row["document_id"]) for row in rows] == before
        writes = attempt_image.merge(tmp_path, repo.generation_id, clusters, results)
        assert {item["new_ref"] for item in writes} == {row["document_id"] for row in repo.list_projection_rows()}
        assert list(repo.database.execute_sql("SELECT reason,COUNT(*) FROM memory_revisions GROUP BY reason")) == [
            ("dreaming_duplicate_merge", 4)]
        for item in writes:
            assert repo.get_document(item["new_ref"])["content_revision"] == 2
            assert item["new_ref"] in repo.list_fts_term_candidates(["词条"], limit=4)
    with closing(storage.open(read_only=True)) as reader:
        assert all(reader.get_document(row["document_id"]) == row for row in rows)


def test_native_dreaming_model_policy(attempt_image):
    from pal.memory.dreaming.clustering import Cluster
    from pal.memory.dreaming.contracts import ClusterResult, ReviewResult
    from pal.shared.isolated_text import IsolatedTextRequest, TextEndpoint, TextPolicy

    image = attempt_image
    endpoint = TextEndpoint("local", 100, ("high", "minimal", "off"), "{}")
    assert image.endpoint_policy(endpoint, 200) == ("off", 100)
    assert image.endpoint_policy(TextEndpoint("other", None, (), "{}"), 77) == (None, 77)
    request = IsolatedTextRequest(endpoint, "private", "review", "s"*9, "中"*91, TextPolicy(100, None, 30))
    assert image.fits(request, None, 0, 46)
    assert not image.fits(request, None, 0, 45)
    assert image.fits(request, 50, 20, 62)
    assert not image.fits(request, 50, 20, 61)
    assert not image.fits(request, 51, 20, 99)
    assert image.fits(request, 10, 20, 32)
    assert not image.fits(request, 10, 20, 31)
    assert image.approved(ReviewResult(approved=True, issues=[]))
    assert not image.approved(ReviewResult(approved=True, issues=["conflict"]))
    assert not image.approved(ReviewResult(approved=False, issues=[]))
    batch = [Cluster(key, "fact", (dict(document_id=key, document_kind="fact", scope="global"),))
             for key in ("a", "b")]
    a, b = [ClusterResult(cluster_id=key, keep_refs=[key], merges=[]) for key in ("a", "b")]
    image.validate_batch(batch, [b, a])
    for invalid in ([a], [b, b], [a, b.model_copy(update={"keep_refs": ["a"]})]):
        with pytest.raises(ValueError):
            image.validate_batch(batch, invalid)


def test_preview_discovery_matches_independently_prepared_legacy_workspace(tmp_path, attempt_image):
    """Each owner prepares its own workspace from the same indexed source."""
    import asyncio
    from pal.memory.dreaming.contracts import DreamingConfig
    from pal.memory.storage import MemoryStorage
    from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED

    expected = _legacy(tmp_path, SEED.split("for name in")[0] + """
from dataclasses import replace
from pal.memory.dreaming.contracts import DreamingConfig
from pal.memory.dreaming.service import DreamingService
from pal.memory.repository import serialize_vector
from pal.memory.service import MemoryService
repo = provider.repository
for i in range(8):
    text = "unique" + str(i)
    result = provider.commit(L3CommitRequest(kind="fact", title=text, summary=text, search_text=text))
    assert result.status == "ok"
    key = result.document_id + ":primary"
    repo.upsert_vector_blob(embedding_id=key, vector_blob=serialize_vector([float(i), 1.0]), dimension=2,
                            profile=provider.migration_identity)
    repo.mark_embedding_ready(embedding_id=key, norm=1.)
assert repo.ensure_vec_index_synced(provider_id=provider.profile["provider_id"],
    model_name=provider.profile["model_name"], dimension=2)
private = MemoryStorage(root / "oracle")
private.deletion_source = storage
private.initialize()
snapshot = private.root / "source.sqlite3"
storage.snapshot(repo, snapshot)
private.migrate(snapshot)
private.inherit_deletions(storage)
owner = replace(provider, repository=private.open(), service=MemoryService(), read_only=False)
private.purge_forgotten(owner.repository, private.deleted_refs())
service = DreamingService(storage=private, provider=owner, llm=None,
                          config=DreamingConfig(neighbors=2, max_group_members=3))
groups = service._prepare("test", "probe")
print(json.dumps([[g.cluster_id, [d["document_id"] for d in g.members],
                   [d["document_id"] for d in g.references]] for g in groups]))
owner.close()
provider.close()
""", {})
    storage = MemoryStorage(tmp_path)
    key = "b" * 32
    target = storage.root / "dry_runs" / key
    target.mkdir(parents=True)
    candidate = asyncio.run(attempt_image.preview_candidate(tmp_path, storage.current(), key))
    docs = attempt_image.snapshot(target, candidate)
    config = DreamingConfig(neighbors=2, max_group_members=3)
    groups = attempt_image.discover(MemoryStorage(target), candidate, docs, config, "probe")
    assert any(len(members) > 1 for _, members, _ in expected)
    assert [[g.cluster_id, [d["document_id"] for d in g.members],
             [d["document_id"] for d in g.references]] for g in groups] == expected


def test_native_catalogue_upgrade_and_late_reminder(tmp_path, attempt_image, monkeypatch):
    from pal.memory.dreaming.catalog import DreamingCatalog
    from pal.memory.storage import MemoryStorage

    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    with storage.connection(write=True) as db:
        db.execute("INSERT OR REPLACE INTO memory_settings(key,value) VALUES('dreaming_config',?)",
                   (json.dumps({"enabled": False, "neighbors": 7}),))

    def unexpected_connection(*args, **kwargs):
        pytest.fail("native catalogue reopened the database through Python")

    monkeypatch.setattr(sqlite3, "connect", unexpected_connection)
    catalog = DreamingCatalog(tmp_path, attempts=attempt_image)
    original = catalog.inspect("config")
    assert original["neighbors"] == 7 and not original["enabled"]
    catalog.configure({"neighbors": 8})
    with pytest.raises(RuntimeError, match="configuration changed"):
        catalog.reserve_manual(expected=original)
    run = catalog.reserve_manual(expected=catalog.inspect("config"))["run_id"]
    catalog.preparation_failed(catalog.scheduled_input(run), ValueError("bad input"))
    row, = catalog.reminders()
    assert row["run_id"] == run
    assert catalog.reserve_manual(resume=True, run_id=run)["status"] == "reserved"
    assert not catalog.project(run, row["status"], row["report_json"], '{"late":true}')
    assert catalog.inspect("status", run)["report"] == {}
    assert not catalog.reminders()


def test_native_catalogue_calendar_cannot_overwrite_concurrent_change(tmp_path, attempt_image, monkeypatch):
    from pal.memory.dreaming import catalog as module
    from pal.memory.storage import MemoryStorage

    MemoryStorage(tmp_path).create_initial()
    catalog = module.DreamingCatalog(tmp_path, attempts=attempt_image)
    original = module.cron_occurrence

    def concurrent_update(*args, **kwargs):
        monkeypatch.setattr(module, "cron_occurrence", original)
        catalog.configure({"neighbors": 8})
        return original(*args, **kwargs)

    monkeypatch.setattr(module, "cron_occurrence", concurrent_update)
    with pytest.raises(RuntimeError, match="settings changed"):
        catalog.configure({"enabled": True, "cron": "30 2 * * *"})
    settings, due = catalog.schedule()
    assert settings["neighbors"] == 8 and not settings["enabled"] and due is None


def test_native_frontier_binds_reviewed_sources_and_completed_groups(attempt_image):
    from types import SimpleNamespace
    from pal.memory.dreaming.clustering import Cluster

    image = attempt_image
    docs = {key: {"document_id": key} for key in "abcdx"}
    groups = [Cluster("first", "fact", tuple(docs[k] for k in "abcd")),
              Cluster("second", "fact", (docs["x"],))]
    frame, batch = image.frontier(groups, docs, preview=False)
    results = [SimpleNamespace(cluster_id=node.cluster_id, notes=[], merges=[]) for node in batch]
    results[0].merges = [SimpleNamespace(source_refs=["b", "a"])]
    receipt = {"source_refs": ["b", "a"], "new_ref": "y"}
    after = {key: {"document_id": key} for key in "cdxy"}

    def advance(writes):
        return image.frontier(groups, after, preview=False, prior=frame, results=results, replacements=writes)

    for wrong in ([], [receipt, receipt], [dict(receipt, source_refs=["a", "b"])],
                  [dict(receipt, new_ref="x")], [dict(receipt, new_ref="a")]):
        with pytest.raises(RuntimeError, match="coverage changed"):
            advance(wrong)
    for wrong_sources in (["a", "a"], ["a", "c"]):
        results[0].merges[0].source_refs = wrong_sources
        with pytest.raises(RuntimeError, match="coverage changed"):
            advance([dict(receipt, source_refs=wrong_sources)])
    results[0].merges[0].source_refs = ["b", "a"]
    results.reverse()
    with pytest.raises(ValueError, match="frontier"):
        advance([receipt])
    results.reverse()
    second, remaining = advance([receipt])
    assert second["settled"] == ["x"]
    node, = remaining
    assert [row["document_id"] for row in node.members] == ["y", "c", "d"]
    kept = [SimpleNamespace(cluster_id=node.cluster_id, notes=["keep"], merges=[])]
    with pytest.raises(RuntimeError, match="coverage changed"):
        image.frontier(groups, {k: after[k] for k in "cdy"}, preview=False, prior=second, results=kept)
    final, empty = image.frontier(groups, after, preview=False, prior=second, results=kept)
    assert not empty and final["outcome"] == "merged" and final["replacements"] == [receipt]
    assert final["notes"] == [{"level": 2, "cluster_id": node.cluster_id, "notes": ["keep"]}]
    assert final["settled"] == sorted(after)


def test_dreaming_handoff_replays_all_successors_and_distinguishes_preview(attempt_image):
    first = dict(source_refs=["a", "b"], new_ref="x")
    last = dict(source_refs=["x", "c"], new_ref="y")
    frame = dict(nodes=[], groups=1, input_records=4, notes=[], replacements=[first, last],
                 merged_groups=2, outcome="merged", settled=["y", "d"])
    review = dict(generation="candidate", stamp="attempt", diagnostics=[])
    profile = dict(usage=dict(calls=4, cost=0., input_tokens=10, output_tokens=2),
                   endpoints=dict(merge="model", review="reviewer"), config_fingerprint="config")

    def finish(value, *, target=review, documents=("d", "y")):
        return attempt_image.finish_review(value, "abcd", documents, **profile, review=target)

    publish, report = finish(frame)
    assert publish and report["generation_id"] == "candidate"
    assert report["review_attempt"] == "attempt" and report["replacements"] == [first, last]
    publish, report = finish(dict(frame, outcome="preview"), target=None)
    assert not publish and report["outcome"] == "preview" and "generation_id" not in report
    unchanged = dict(frame, replacements=[], merged_groups=0, outcome="no_changes", settled=list("abcd"))
    publish, report = finish(unchanged, documents="abcd")
    assert not publish and report["groups"] == 1 and "replacements" not in report
    with pytest.raises(ValueError, match="frontier"):
        finish(dict(frame, nodes=[[0, []]]))
    for bad in ([last, first], [first, dict(last, source_refs=["a", "c"])],
                [first, dict(last, new_ref="a")], [first, dict(last, source_refs=["x", "x"])]):
        with pytest.raises(RuntimeError, match="coverage"):
            finish(dict(frame, replacements=bad))
    with pytest.raises(RuntimeError, match="coverage"):
        finish(frame, target=None)
    with pytest.raises(RuntimeError, match="coverage"):
        finish(frame, documents=["y"])
