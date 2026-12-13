"""Independent FF copy and final publication through the real physical provider port."""
from __future__ import annotations

import json
import os
import selectors
import shutil
import sqlite3
import subprocess

import pytest

from tests.native_dreaming_fixture import attempt_image, dreaming_image  # noqa: F401
from pal.memory.storage import MemoryStorage
from pal.memory.swap_state import SwapPhase
from pal.memory.swap_store import SwapStore
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment

LATE = """
import json,sys
from pathlib import Path
from types import SimpleNamespace
from pal.core.runtime_config import RuntimeConfig
from pal.memory.embedding import build_ollama_embedding_provider_from_config
from pal.memory.contracts import L3CommitRequest,L3CorrectRequest
from pal.memory.storage import MemoryStorage
from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin
root=Path(sys.argv[1])
storage=MemoryStorage(root)
provider=SQLiteVecL3Plugin(service=SimpleNamespace(project_mutation=lambda _:None,remove_projected_entries=lambda _:None),repository=storage.open(),
    embedding_provider=build_ollama_embedding_provider_from_config(RuntimeConfig.load(root)))
result=provider.commit(L3CommitRequest(kind='fact', title='late', summary='late', search_text='late'))
assert result.status=='ok'
corrected=provider.correct(L3CorrectRequest(result.document_id,summary='late correction'))
assert corrected.status=='ok'
provider.close()
print(json.dumps({'id':corrected.document_id,'old':result.document_id}))
"""


@pytest.mark.parametrize("mode", ["late", "pause", "stale", "publication-failure", "bind-failure", "identity", "snapshot-failure"])
def test_independent_generation_worker(provider, tmp_path, mode):
    model_url, *_ = provider
    root = tmp_path / "runtime"
    _seed(root, model_url)
    _legacy(root, SEED, {})
    storage = MemoryStorage(root)
    store = SwapStore(storage)
    profile = storage.generation_profile("initial")
    job = store.create("sqlite_vec_l3", "sqlite_vec_l3", profile, source_generation="initial")
    driver = _build() / "native_python_channel_driver"
    if not driver.is_file():
        pytest.skip("actual native language worker build not supplied")

    def command(action):
        args = [str(driver), "--swap-worker", str(root), job.job_id, action]
        if os.environ.get("PAL_NATIVE_SWAP_GENERATION_MEMCHECK") == "1":
            args = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--track-fds=yes", *args]
            if log := os.environ.get("PAL_NATIVE_SWAP_GENERATION_MEMCHECK_LOG"):
                args.insert(1, f"--log-file={log}")
        return args

    def run(action):
        result = subprocess.run(command(action), env=_edge_environment(), text=True, capture_output=True, timeout=90)
        assert result.returncode == 0, (result.stdout, result.stderr)
        return [json.loads(line) for line in result.stdout.splitlines()]

    if mode == "snapshot-failure":
        # The native candidate reservation and physical backup commit,
        # but journal cursor settlement refuses. The actual raw
        # reservation (not the pre-reservation job) owns the error.
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER refuse_cursor BEFORE UPDATE ON memory_swap_jobs WHEN NEW.candidate_generation=OLD.candidate_generation AND json_extract(NEW.state_json,'$.cursor')<>json_extract(OLD.state_json,'$.cursor') BEGIN SELECT RAISE(ABORT,'fixture'); END")
        receipt=run("generation-finish")[0]
        durable=store.load(job.job_id)
        assert receipt["stage"]==5 and durable.phase is SwapPhase.COPYING and durable.cursor==0,receipt
        assert durable.candidate_generation and storage.path(durable.candidate_generation).is_file()
        assert durable.error=="Native migration snapshot refused" and storage.current()=="initial"
        with storage.connection(write=True) as db:
            db.execute("DROP TRIGGER refuse_cursor")
        final=run("generation-finish")[-1]
        assert final["stage"]==1 and storage.current()!=durable.candidate_generation
        return
    if mode == "identity":
        with (root / "config.toml").open("a") as stream:
            stream.write('\n[memory]\nembedding_ollama_model_name="other-model"\n')
        event = run("generation-finish")[0]
        assert event["stage"] == 3 and store.load(job.job_id) == job, event
        return
    if mode == "pause":
        receipts = run("generation-pause")
        assert receipts[0]["stage"] == 0 and receipts[-1]["event"] == "paused", receipts
        before = store.load(job.job_id)
        assert before.paused and before.phase is SwapPhase.CATCHING_UP and storage.current() == "initial"
        events = run("generation-finish")
        assert events[-1]["stage"] == 1 and events[-1]["released"], events
        assert storage.current() != before.candidate_generation
        assert store.load(job.job_id).phase is SwapPhase.COMMITTED
        return

    process = subprocess.Popen(command("generation-wait"), env=_edge_environment(), text=True,
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        assert process.stdout is not None and process.stdin is not None
        with selectors.DefaultSelector() as selector:
            selector.register(process.stdout, selectors.EVENT_READ)
            assert selector.select(30), "native copy did not join"
        copied_line = process.stdout.readline()
        if not copied_line:
            _, err = process.communicate(timeout=5)
            pytest.fail(f"native copy exited before receipt: {err}")
        first = json.loads(copied_line)
        assert first["stage"] == 0, first
        copied = store.load(job.job_id)
        assert copied.phase is SwapPhase.CATCHING_UP and storage.current() == "initial" and not storage.is_frozen("initial")
        if mode == "stale":
            store.pause(job.job_id)
        else:
            _legacy(root, LATE, {})
        if mode == "publication-failure":
            with storage.connection(write=True) as db:
                db.execute("CREATE TRIGGER refuse_publish BEFORE UPDATE ON memory_head BEGIN SELECT RAISE(ABORT,'fixture'); END")
        if mode == "bind-failure":
            with sqlite3.connect(storage.path(copied.candidate_generation)) as db:
                db.execute("CREATE TRIGGER refuse_bind BEFORE INSERT ON memory_embedding_configuration BEGIN SELECT RAISE(ABORT,'fixture'); END")
        out, err = process.communicate("go\n", timeout=60)
        assert process.returncode == 0, (out, err)
        final = json.loads(out.splitlines()[-1])
        durable = store.load(job.job_id)
        if mode == "stale":
            assert final["stage"] == 10 and storage.current() == "initial" and durable.paused, final
        elif mode == "publication-failure":
            assert final["stage"] == 15 and final["publication"] == 0 and final["released"], final
            assert storage.current() == "initial" and durable.phase is SwapPhase.READY and not storage.is_frozen("initial")
            with storage.connection() as db:
                assert db.execute("SELECT count(*) FROM archive_records").fetchone()[0] == 0
        elif mode == "bind-failure":
            assert final["stage"] == 16 and final["publication"] == 1 and final["released"], final
            assert storage.current() == copied.candidate_generation and durable.phase is SwapPhase.COMMITTED
            assert storage.is_retired("initial") and not storage.is_frozen("initial")
            # A failed physical binding must not turn the committed head
            # back into a private candidate or permit another publication.
            assert run("generation-finish")[0]["stage"] == 2
        else:
            assert final["stage"] == 1 and final["publication"] == 1 and final["released"], final
            assert storage.current() == copied.candidate_generation and durable.phase is SwapPhase.COMMITTED
            with sqlite3.connect(storage.path(storage.current())) as db:
                assert db.execute("SELECT count(*) FROM memory_facts WHERE lifecycle='active'").fetchone()[0] == 3
                assert db.execute("SELECT count(*) FROM memory_facts WHERE summary='late correction'").fetchone()[0] == 1
            with storage.connection() as db:
                assert db.execute("SELECT count(*) FROM archive_records").fetchone()[0] == 1
    finally:
        if process.poll() is None:
            process.kill()
            process.communicate(timeout=5)


def test_independent_generation_new_job_without_python_manager(provider, tmp_path):
    model_url, *_ = provider
    root = tmp_path / "runtime"
    _seed(root, model_url)
    _legacy(root, SEED, {})
    storage = MemoryStorage(root)
    with storage.connection() as db:
        assert db.execute("SELECT 1 FROM sqlite_master WHERE name='memory_swap_jobs'").fetchone() is None
    driver = _build() / "native_python_channel_driver"
    if not driver.is_file():
        pytest.skip("actual native language worker build not supplied")
    result = subprocess.run([str(driver), "--swap-worker", str(root), "unused", "generation-new"],
                            env=_edge_environment(), text=True, capture_output=True, timeout=90)
    assert result.returncode == 0, (result.stdout, result.stderr)
    prepared, final = [json.loads(line) for line in result.stdout.splitlines()]
    assert prepared["stage"] == 0 and prepared["creation"] == 1, prepared
    assert final["stage"] == 1 and final["publication"] == 1 and final["released"], final
    row = json.loads(final["job"])
    assert row["job_id"].startswith("swap_") and len(row["job_id"]) == 37
    assert row["candidate_generation"] == storage.current() and row["target_provider"] == "sqlite_vec_l3"
    assert SwapStore(storage).load(row["job_id"]).phase is SwapPhase.COMMITTED


# Stop the pinned oracle at the publication boundary. It performs discovery,
# model review, merge, verification and the durable publishing transition.
REVIEWED = """
import asyncio, json, sys
from pathlib import Path
from unittest.mock import patch
from pal.core.runtime_config import RuntimeConfig
from pal.memory import change_capture
from pal.memory.contracts import L3CommitRequest
from pal.memory.dreaming.service import DreamingService
from pal.memory.embedding import build_ollama_embedding_provider_from_config
from pal.memory.generation_maintenance import GenerationMaintenance
from pal.memory.service import MemoryService
from pal.memory.storage import MemoryStorage
from pal.memory.swap_store import SwapStore
from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin
from tests.test_memory_dreaming import ReviewingLLM
root = Path(sys.argv[1])
storage = MemoryStorage(root)
storage.create_initial()
provider = SQLiteVecL3Plugin(service=MemoryService(), repository=storage.open(),
    embedding_provider=build_ollama_embedding_provider_from_config(RuntimeConfig.load(root)))
for title in ("Explicit APIs", "API design"):
    result = provider.commit(L3CommitRequest(kind="fact", title=title, summary="Nathan prefers explicit public APIs.",
        search_text="Nathan explicit APIs interfaces", topics=["API"]))
    assert result.status == "ok"
receipt = {}
def observe(store, source, candidate, *, run_id, report):
    receipt.update(run=run_id, candidate=candidate.generation_id, report=json.dumps(report),
        before=change_capture.content_digest(source.database.connection()),
        after=change_capture.content_digest(candidate.database.connection()),
        cursor=change_capture.cursor(source.database.connection()))
async def handoff(maintenance, store, job, candidate):
    assert candidate.generation_id == receipt["candidate"]
with patch.object(SwapStore, "adopt_reviewed_candidate", observe), patch.object(GenerationMaintenance, "publish", handoff):
    result = asyncio.run(DreamingService(storage=storage, provider=provider, llm=ReviewingLLM()).run())
assert result["status"] == "publishing" and receipt["before"] != receipt["after"], result
provider.close()
print(json.dumps(receipt))
"""


PUBLISH_REVIEW = """
import json, sys
from pathlib import Path
from pal.memory.storage import MemoryStorage
from pal.memory.swap_store import SwapStore
receipt = json.load(sys.stdin)
storage = MemoryStorage(Path(sys.argv[1]))
store = SwapStore(storage)
source = storage.open()
candidate = storage.open(receipt["candidate"])
source.freeze()
try:
    job = store.adopt_reviewed_candidate(source, candidate, run_id=receipt["run"], report=json.loads(receipt["report"]))
    store.publish(job, source, candidate)
finally:
    source.thaw()
    candidate.close()
    source.close()
print(json.dumps(job.job_id))
"""


def _published_snapshot(storage):
    with storage.connection() as db:
        job = json.loads(db.execute("SELECT state_json FROM memory_swap_jobs").fetchone()[0])
        del job["job_id"]  # Independently allocated on each branch.
        return (
            job, storage.current(), storage.active_provider_id(), storage.generation_profile(storage.current()),
            tuple(db.execute("SELECT run_id,status,source_generation,report_json FROM dreaming_runs").fetchone()),
            [tuple(row) for row in db.execute("SELECT document_id,content_revision,document_json,successors_json,reason "
                                             "FROM archive_records ORDER BY document_id")],
            [tuple(row) for row in db.execute("SELECT document_id,body FROM archive_fts ORDER BY document_id")],
        )


@pytest.fixture
def reviewed_root(provider, tmp_path):
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    from threading import Thread

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            assert self.path == "/api/embed"
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            body = json.dumps({"embeddings": [[1., 2., 3.] for _ in request["input"]]}).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    root = tmp_path / "runtime"
    _seed(root, provider[0])
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        with (root / "config.toml").open("a") as config:
            config.write(f'\n[memory]\nembedding_ollama_local_base_url="http://127.0.0.1:{server.server_port}"\n')
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield root
        finally:
            server.shutdown()
            thread.join()


@pytest.mark.parametrize("mode", ["merge", "late", "bind-failure", "profile"])
def test_reviewed_generation_worker(reviewed_root, mode):
    root = reviewed_root
    receipt = _legacy(root, REVIEWED, {})
    storage = MemoryStorage(root)
    driver = _build() / "native_python_channel_driver"
    if not driver.is_file():
        pytest.skip("actual native language worker build not supplied")

    def run(value):
        result = subprocess.run([str(driver), "--swap-worker", str(root), json.dumps(value), "generation-reviewed"],
                                env=_edge_environment(), text=True, capture_output=True, timeout=90)
        assert result.returncode == 0, (result.stdout, result.stderr)
        return json.loads(result.stdout)

    if mode == "merge":
        # Both publishers start with byte-identical, closed databases.
        oracle = shutil.copytree(root, root.parent / "legacy-publisher")
        _legacy(oracle, PUBLISH_REVIEW, receipt)
    assert run(dict(receipt, report="{}"))["stage"] == 10
    assert storage.current() == "initial" and not storage.is_frozen("initial")
    if mode == "profile":
        with (root / "config.toml").open("a") as stream:
            stream.write('embedding_ollama_model_name="other-model"\n')
        refused = run(receipt)
        assert refused["stage"] == 3 and refused["publication"] is None and not refused["released"], refused
        assert storage.current() == "initial" and not storage.is_frozen("initial")
        return
    if mode == "late":
        _legacy(root, LATE, {})
    if mode == "bind-failure":
        with sqlite3.connect(storage.path(receipt["candidate"])) as db:
            db.execute("CREATE TRIGGER refuse_bind BEFORE INSERT ON memory_embedding_configuration BEGIN SELECT RAISE(ABORT,'fixture'); END")
    final = run(receipt)
    assert final["released"] and final["data"] is None and not storage.is_frozen("initial"), final
    if mode == "late":
        assert final["stage"] == 15 and final["publication"] == 0 and storage.current() == "initial", final
        with storage.connection() as db:
            assert db.execute("SELECT status FROM dreaming_runs").fetchone()[0] == "publishing"
            assert db.execute("SELECT count(*) FROM memory_swap_jobs").fetchone()[0] == 0
        return
    assert final["stage"] == (16 if mode == "bind-failure" else 1) and final["publication"] == 1, final
    assert storage.current() == receipt["candidate"] and storage.is_retired("initial")
    job = SwapStore(storage).load(json.loads(final["job"])["job_id"])
    assert job.phase is SwapPhase.COMMITTED and job.dreaming_run_id == receipt["run"]
    assert job.verified_digest == receipt["after"] and job.source_digest == receipt["before"]
    with storage.connection() as db:
        assert tuple(db.execute("SELECT status,report_json FROM dreaming_runs").fetchone()) == ("completed", receipt["report"])
        assert db.execute("SELECT count(*) FROM archive_records").fetchone()[0] == 2
    if mode == "merge":
        assert _published_snapshot(storage) == _published_snapshot(MemoryStorage(oracle))
    assert run(receipt)["stage"] == 10


@pytest.mark.parametrize("mode", ["merge", "unchanged", "late", "withdrawn"])
def test_plugin_candidate_native_publication(reviewed_root, mode, attempt_image, monkeypatch):
    import asyncio
    from dataclasses import asdict, fields
    from datetime import datetime, timedelta, timezone

    from pal.core.runtime_config import RuntimeConfig
    from pal.llm.portable_text import PortableTextModel
    from pal.memory.dreaming.catalog import DreamingCatalog
    from pal.plugins.l3.native_review_facade import _EmbeddingConfiguration
    from pal.plugins_builtin.dreaming.candidate import prepare
    from tests.test_memory_dreaming import ReviewingLLM

    root = reviewed_root
    _legacy(root, REVIEWED.split("receipt = {}")[0] + "provider.close()\nprint('{}')", {})
    storage = MemoryStorage(root)
    catalog = DreamingCatalog(root, attempts=attempt_image)
    catalog.configure({"enabled": True, "cron": "* * * * *"})
    run = catalog.claim_due(datetime.now(timezone.utc) + timedelta(minutes=2)).run_id
    assert run
    runtime = RuntimeConfig.load(root)
    values = tuple(getattr(runtime, field.name) for field in fields(_EmbeddingConfiguration))

    class DuringReview(ReviewingLLM):
        async def respond(self, request):
            if not self.calls:
                if mode == "late":
                    _legacy(root, LATE, {})
                if mode == "withdrawn":
                    catalog.configure({"enabled": False})
            return await super().respond(request)

    from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin

    def forbidden_refresh(*args, **kwargs):
        pytest.fail("Dreaming used the legacy Python index worker")

    from pal.memory.dreaming import pipeline

    monkeypatch.setattr(SQLiteVecL3Plugin, "__post_init__", forbidden_refresh)
    monkeypatch.setattr(SQLiteVecL3Plugin, "refresh_indexes", forbidden_refresh)
    monkeypatch.setattr(MemoryStorage, "candidate", forbidden_refresh)
    monkeypatch.setattr(pipeline, "_insert", forbidden_refresh)
    monkeypatch.setattr(pipeline, "retire_document", forbidden_refresh)
    model = PortableTextModel(DuringReview(merge=mode != "unchanged"))
    if mode in ("late", "withdrawn"):
        with pytest.raises(RuntimeError, match="changed before handoff"):
            asyncio.run(prepare(root, run, model, "fixture", values, image=attempt_image))
        failed = catalog.inspect("status", run)
        assert failed["status"] == "failed" and storage.current() == "initial"
        if mode == "late":
            assert failed["report"]["failure_reminder"] == {"scheduled": False}
        else:
            assert failed["report"]["reason"] == "automatic_schedule_disabled"
        return
    candidate = asyncio.run(prepare(root, run, model, "fixture", values, image=attempt_image))
    assert storage.current() == "initial" and not storage.is_frozen("initial")
    with pytest.raises(RuntimeError, match="no longer admitted"):
        asyncio.run(prepare(root, run, model, "fixture", values, image=attempt_image))
    if mode == "unchanged":
        assert candidate is None
        assert catalog.inspect("status", run)["status"] == "completed"
        assert catalog.inspect("status", run)["report"]["outcome"] == "no_changes"
        return
    assert candidate and candidate.source == "initial"
    assert catalog.inspect("status", run)["status"] == "publishing"
    receipt = asdict(candidate)
    oracle = shutil.copytree(root, root.parent / "legacy-publisher")
    _legacy(oracle, PUBLISH_REVIEW, receipt)
    driver = _build() / "native_python_channel_driver"
    if not driver.is_file():
        pytest.skip("actual native language worker build not supplied")

    def background(scenario):
        result = subprocess.run([str(driver), "--swap-worker", str(root), json.dumps(receipt), "generation-bg-" + scenario],
                                env=_edge_environment(), text=True, capture_output=True, timeout=90)
        assert result.returncode == 0, (scenario, result.stdout, result.stderr)
        return json.loads(result.stdout)

    for scenario, diagnostic in (("stop-wait", "Review interrupted before admission"),
                                 ("refuse", "Review submission refused"),
                                 ("wrong", "Reviewed generation identity mismatch"),
                                 ("stop", "Review interrupted before publication"),
                                 ("keep", "")):
        held = scenario != "stop-wait"
        assert background(scenario) == {"claimed": held, "released": held, "error": diagnostic}
        assert storage.current() == "initial" and not storage.is_frozen("initial")
        assert catalog.inspect("status", run)["status"] == "publishing"
    final = background("publish")
    assert final["released"] and final["stage"] == 1 and final["publication"] == 1, final
    assert storage.current() == candidate.candidate and storage.is_retired("initial")
    assert catalog.inspect("status", run)["status"] == "completed"
    assert _published_snapshot(storage) == _published_snapshot(MemoryStorage(oracle))


def test_private_generation_evidence_and_embedding_fence(reviewed_root, attempt_image):
    import asyncio
    from contextlib import closing
    from dataclasses import fields

    from pal.core.runtime_config import RuntimeConfig
    from pal.memory import change_capture
    from pal.plugins.l3.native_review_facade import _EmbeddingConfiguration

    root = reviewed_root
    _legacy(root, REVIEWED.split("receipt = {}")[0] + "provider.close()\nprint('{}')", {})
    storage = MemoryStorage(root)
    runtime = RuntimeConfig.load(root)
    values = tuple(getattr(runtime, field.name) for field in fields(_EmbeddingConfiguration))
    source = storage.current()

    def capture(generation):
        with closing(sqlite3.connect(storage.path(generation))) as db:
            return ((change_capture.content_digest(db), change_capture.cursor(db)),
                    [db.execute(f"SELECT * FROM {table} ORDER BY 1").fetchall()
                     for table in ("memory_embedding_space", "memory_embedding_configuration", "memory_embeddings")])

    async def check():
        original = capture(source)
        candidate, cursor = await attempt_image.reserve(root, source)
        assert original == capture(candidate)
        assert cursor == original[0][1]
        assert original[0] == await attempt_image.evidence(root, candidate)
        assert original[0] == await attempt_image.evidence(root, source)
        with pytest.raises(RuntimeError, match="private embedding identity"):
            await attempt_image.refresh(root, candidate, ("other-model", *values[1:]), bind=True)
        with pytest.raises(RuntimeError, match="private embedding identity"):
            await attempt_image.refresh(root, source, values, bind=True)
        assert original == capture(candidate) == capture(source)
        assert storage.current() == source and not storage.is_published(candidate)

    asyncio.run(check())
