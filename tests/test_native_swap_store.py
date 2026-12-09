"""Native durable memory swap state and atomic publication transactions."""
from __future__ import annotations

from contextlib import closing
from dataclasses import asdict
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import threading
import time

import pytest

from pal.memory.contracts import L3CommitRequest
from pal.memory.embedding import HashingEmbedder
from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
from pal.memory.native_swap_store import NativeSwapStoreError, SwapExtent, SwapOperation, SwapStage
from pal.memory.service import MemoryService
from pal.memory.storage import MemoryStorage
from pal.memory.swap_state import SwapEvent, SwapPhase
from pal.memory.swap_store import SwapStore
from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin
from pal.shared.text_search import jieba_fts_text
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_job_state_without_python_catalogue_or_reducer(native_module, tmp_path, monkeypatch):
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    owner = NativeMemoryCatalogueInitialization(native_module)
    storage = MemoryStorage(tmp_path, catalogue_initializer=owner)
    def unexpected(*args, **kwargs):
        pytest.fail("native durable job called a portable authority")
    monkeypatch.setattr(MemoryStorage, "connection", unexpected)
    import pal.memory.swap_store as module
    monkeypatch.setattr(module, "reduce_swap", unexpected)
    store = SwapStore(storage)
    job = store.create("sqlite_vec_l3", "replacement", {}, source_generation="initial")
    assert store.load(job.job_id) == job
    assert store.pending() == [job]
    # Re-attaching an existing schema while another writer holds the
    # catalogue is read-only, not a needless writer admission.
    with closing(sqlite3.connect(storage.catalog_path)) as other:
        other.execute("BEGIN IMMEDIATE")
        assert SwapStore(storage).load(job.job_id) == job
        with pytest.raises(NativeSwapStoreError) as failed:
            store.advance(job, SwapEvent.SNAPSHOT)
        assert failed.value.receipt.stage is SwapStage.BEGIN
        assert job.phase is SwapPhase.PREPARING
    stale = store.load(job.job_id)
    held = threading.Event()
    def transient_writer():
        with closing(sqlite3.connect(storage.catalog_path)) as db:
            db.execute("BEGIN IMMEDIATE")
            held.set()
            time.sleep(0.04)
            db.rollback()
    competing = threading.Thread(target=transient_writer)
    competing.start()
    try:
        assert held.wait(2)
        store.advance(job, SwapEvent.SNAPSHOT)
    finally:
        competing.join(timeout=2)
    assert not competing.is_alive() and job.phase is SwapPhase.COPYING
    with pytest.raises(NativeSwapStoreError) as failed:
        store.save(stale)
    assert failed.value.receipt.stage is SwapStage.STALE
    with pytest.raises(NativeSwapStoreError) as failed:
        store.advance(job, SwapEvent.VERIFIED)
    assert failed.value.receipt.stage is SwapStage.GUARD
    assert store.load(job.job_id).phase is SwapPhase.COPYING
    store.advance(job, SwapEvent.ABANDON)
    assert store.pending() == []
    with pytest.raises(ValueError, match="Unknown memory swap job"):
        store.load("missing")


@pytest.mark.parametrize("kind", ["publish", "trigger", "stale", "unfenced", "busy", "revision_payload"])
def test_noexcept_swap_publication_driver(tmp_path, kind):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_swap_store_driver" if build else None
    if driver is None or not driver.exists():
        pytest.skip("native swap store driver not built")
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    source = storage.open()
    candidate = None
    other = None
    provider = SQLiteVecL3Plugin(MemoryService(), repository=source, embedder=HashingEmbedder())
    memcheck = os.environ.get("PAL_NATIVE_SWAP_STORE_MEMCHECK") == "1"
    try:
        saved = provider.commit(L3CommitRequest(kind="fact", title="fixture", summary="fixture summary", search_text="fixture"))
        # A historic revision, deliberately unrelated to live tool effects.
        doc = json.dumps({"title": "old fixture", "summary": "old summary"})
        source.database.execute_sql("INSERT INTO memory_revisions VALUES(?,?,?,?,?,0)",
                                    ("fact:historical", 1, doc, "[]", "fixture"))
        storage.pin("old-reader")
        store = SwapStore(storage)
        job = store.create(provider.provider_id, provider.provider_id, provider.migration_identity,
                           source_generation="initial")
        store.advance(job, SwapEvent.SNAPSHOT)
        candidate = store.capture(job)
        provider.prepare_generation(candidate)
        store.advance(job, SwapEvent.COPIED)
        source.freeze()
        documents = store.catch_up(job, candidate)
        provider.prepare_generation(candidate, tuple(documents))
        store.verify(job, source, candidate)
        rows = candidate.database.execute_sql("SELECT document_id,revision,document_json,successors_json,reason FROM memory_revisions WHERE archived=0").fetchall()
        job.indexes_ready = candidate.inventory()["retryable_embeddings"] == 0
        storage.seal(candidate)
        if kind == "trigger":
            with storage.connection(write=True) as db:
                db.execute("CREATE TRIGGER fail_publish BEFORE UPDATE ON memory_head BEGIN SELECT RAISE(ABORT,'fixture'); END")
        elif kind == "stale":
            job.cursor += 1
        elif kind == "unfenced":
            source.thaw()
        elif kind == "busy":
            other = sqlite3.connect(storage.catalog_path)
            other.execute("BEGIN IMMEDIATE")
        archive = [[*row, jieba_fts_text("old fixture\nold summary\n\n")] for row in rows]
        if kind == "revision_payload":
            archive[0][2] = '{"title":"forged"}'
        payload = json.dumps({"job": asdict(job), "revisions": archive, "profile_json": json.dumps(job.profile, sort_keys=True)})
        command = [str(driver), str(tmp_path), str(int(SwapOperation.PUBLISH)), payload, "stamp", "0", "3"]
        if memcheck:
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", *command]
        result = subprocess.run(command, text=True, capture_output=True, timeout=40)
        assert result.returncode == (0 if kind == "publish" else 1), result.stderr
        if memcheck:
            assert "ERROR SUMMARY: 0 errors" in result.stderr
        stage, system, sqlite, cleanup, extent = map(int, result.stdout.splitlines()[0].split())
        assert not system and not cleanup
        if other is not None:
            other.close()
            other = None
        with storage.connection() as db:
            archive_count = db.execute("SELECT count(*) FROM archive_records").fetchone()[0]
            fts_count = db.execute("SELECT count(*) FROM archive_fts").fetchone()[0]
        if kind == "publish":
            assert stage == 0 and extent == SwapExtent.COMMITTED
            assert archive_count == fts_count == 1
            assert storage.current() == job.candidate_generation
            assert store.load(job.job_id).phase is SwapPhase.COMMITTED
            assert storage.pinned("old-reader") == "initial"
            with closing(storage.open(read_only=True)) as mounted:
                assert mounted.get_document(saved.document_id) is not None
        else:
            assert stage and sqlite and extent == SwapExtent.NOT_APPLIED
            assert storage.current() == "initial" and archive_count == fts_count == 0
            assert store.load(job.job_id).phase is SwapPhase.READY
    finally:
        if other is not None:
            other.close()
        if source.owns_write_fence:
            source.thaw()
        if candidate is not None:
            candidate.close()
        source.close()


def test_noexcept_pause_is_exact_and_preserves_opaque_job_data(tmp_path):
    from pal.memory.swap_store import SwapJob
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_swap_store_driver" if build else None
    if driver is None or not driver.is_file():
        pytest.skip("native swap store driver not built")
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    store = SwapStore(storage)
    job = SwapJob("job-pause", "sqlite_vec_l3", "replacement", storage.current(),
                  phase=SwapPhase.COPYING, report={"wide": 2**100, "note": "opaque"})
    terminal = SwapJob("job-terminal", "sqlite_vec_l3", "replacement", storage.current(), phase=SwapPhase.COMPLETE)
    foreign = SwapJob("job-foreign", "sqlite_vec_l3", "replacement", storage.current(), dreaming_run_id="separate-owner")
    duplicate = SwapJob("job-duplicate", "sqlite_vec_l3", "replacement", storage.current())
    for item in (job, terminal, foreign, duplicate):
        store.save(item)
    with storage.connection(write=True) as db:
        raw = db.execute("SELECT state_json FROM memory_swap_jobs WHERE job_id=?", (duplicate.job_id,)).fetchone()[0]
        db.execute("UPDATE memory_swap_jobs SET state_json=? WHERE job_id=?", (raw[:-1] + ',"error":"duplicate"}', duplicate.job_id))

    def rows():
        with storage.connection() as db:
            return {row[0]: tuple(row) for row in db.execute("SELECT * FROM memory_swap_jobs")}
    before = rows()

    def pause(identity):
        command = [str(driver), str(tmp_path), "8", identity, "fixture-pause", "0", "0"]
        if os.environ.get("PAL_NATIVE_SWAP_STORE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
        result = subprocess.run(command, text=True, capture_output=True, timeout=30)
        assert result.returncode != 99, result.stderr
        header, *data = result.stdout.splitlines()
        return tuple(map(int, header.split())), [json.loads(line) for line in data]

    receipt, observed = pause(job.job_id)
    assert receipt == (0, 0, 0, 0, 1)
    assert observed == [{**asdict(job), "paused": True, "error": "Migration paused; resume this job to continue"}]
    assert store.load(job.job_id).report == job.report
    receipt, observed = pause(terminal.job_id)
    assert receipt == (0, 0, 0, 0, 0) and observed == [asdict(terminal)]
    for identity, stage, code in ((foreign.job_id, SwapStage.GUARD, sqlite3.SQLITE_AUTH),
                                  (duplicate.job_id, SwapStage.READ, sqlite3.SQLITE_CORRUPT),
                                  ("missing", SwapStage.READ, sqlite3.SQLITE_NOTFOUND)):
        receipt, _ = pause(identity)
        assert receipt[0] == stage and receipt[2] == code and receipt[4] == 0
    assert {key: row for key, row in rows().items() if key != job.job_id} == {key: row for key, row in before.items() if key != job.job_id}

    with storage.connection(write=True) as db:
        db.execute("CREATE TRIGGER refuse_pause BEFORE UPDATE ON memory_swap_jobs BEGIN SELECT RAISE(ABORT,'fixture'); END")
    snapshot = rows()
    receipt, _ = pause(job.job_id)
    assert receipt[0] == SwapStage.WRITE and receipt[4] == 0
    assert rows() == snapshot
    assert storage.current() == job.source_generation


def test_noexcept_launch_claim_binds_exact_row_head_and_provider(tmp_path):
    from pal.memory.swap_store import SwapJob
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_swap_store_driver" if build else None
    if driver is None or not driver.is_file():
        pytest.skip("native swap store driver not built")
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    store = SwapStore(storage)
    job = SwapJob("job-launch", "sqlite_vec_l3", "replacement", storage.current(),
                  paused=True, error="paused fixture", profile={"model_name": "fixture"}, report={"wide": 2**100})
    foreign = SwapJob("job-foreign-launch", "sqlite_vec_l3", "replacement", storage.current(), dreaming_run_id="foreign")
    terminal = SwapJob("job-terminal-launch", "sqlite_vec_l3", "replacement", storage.current(), phase=SwapPhase.COMPLETE)
    for item in (job, foreign, terminal):
        store.save(item)

    def invoke(op, payload):
        command = [str(driver), str(tmp_path), str(int(op)), json.dumps(payload, ensure_ascii=False), "fixture-launch", "0", "0"]
        if os.environ.get("PAL_NATIVE_SWAP_STORE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
        result = subprocess.run(command, text=True, capture_output=True, timeout=30)
        assert result.returncode != 99, result.stderr
        header, *data = result.stdout.splitlines()
        return tuple(map(int, header.split())), [json.loads(line) for line in data]

    def prepare(identity, resume):
        return invoke(SwapOperation.LAUNCH_PREPARE, {"job_id": identity, "resume": resume})

    def claim(plan, *, profile=job.profile, resume=True, target="replacement"):
        return invoke(SwapOperation.LAUNCH_CLAIM, {"job_id": job.job_id, "resume": resume, "head": plan["head"],
                      "job_json": plan["job_json"], "profile": profile, "target_provider": target})

    receipt, result = prepare(job.job_id, False)
    assert receipt == (0, 0, 0, 0, 0) and result[0]["action"] == "ignore"
    assert store.load(job.job_id) == job
    receipt, result = prepare(terminal.job_id, True)
    assert receipt == (0, 0, 0, 0, 0) and result[0]["action"] == "ignore"
    receipt, _ = prepare(foreign.job_id, True)
    assert receipt[0] == SwapStage.GUARD and receipt[2] == sqlite3.SQLITE_AUTH and receipt[4] == 0

    receipt, (plan,) = prepare(job.job_id, True)
    assert receipt == (0, 0, 0, 0, 0) and plan["action"] == "run" and plan["needs_source"]
    assert json.loads(plan["job_json"]) == asdict(job)
    for kwargs in ({"profile": {"model_name": "changed"}}, {"target": "wrong"}):
        receipt, _ = claim(plan, **kwargs)
        assert receipt[0] == SwapStage.GUARD and receipt[2] == sqlite3.SQLITE_MISMATCH and receipt[4] == 0
    receipt, _ = claim(plan, resume=False)
    assert receipt[0] == SwapStage.STALE and receipt[4] == 0
    assert store.load(job.job_id) == job

    # An exact row token is not just a phase string. Change only opaque
    # local report metadata; the old claim must not clear the pause.
    job.report["new"] = "revision changed"
    store.save(job)
    receipt, _ = claim(plan)
    assert receipt[0] == SwapStage.STALE and receipt[4] == 0
    assert store.load(job.job_id) == job
    _, (plan,) = prepare(job.job_id, True)
    receipt, (admitted,) = claim(plan)
    assert receipt == (0, 0, 0, 0, 1) and admitted["action"] == "run"
    assert json.loads(admitted["job_json"]) == {**asdict(job), "paused": False, "error": ""}
    assert store.load(job.job_id).report == job.report
    receipt, _ = claim(plan)
    assert receipt[0] == SwapStage.STALE and receipt[4] == 0

    # A known failed but unpaused prepublication job has a durable
    # launch receipt before any copy. Clear only the exact old diagnostic.
    failed = store.load(job.job_id)
    failed.error = "known candidate preparation refusal"
    store.save(failed)
    _, (failed_plan,) = prepare(job.job_id, True)
    receipt, (retry_admitted,) = claim(failed_plan)
    assert receipt == (0, 0, 0, 0, 1)
    assert json.loads(retry_admitted["job_json"]) == {**asdict(failed), "error": ""}
    assert store.load(job.job_id).report == job.report

    receipt, (next_plan,) = prepare(job.job_id, False)
    assert receipt == (0, 0, 0, 0, 0) and next_plan["action"] == "run"
    # A different committed head invalidates even an unchanged row token.
    with storage.connection(write=True) as db:
        db.execute("INSERT INTO generations VALUES('successor','stamp','stamp',NULL,0)")
        db.execute("INSERT INTO generation_bindings VALUES('successor','sqlite_vec_l3','{}')")
        db.execute("UPDATE generations SET retired_at='stamp' WHERE generation_id='initial'")
        db.execute("UPDATE memory_head SET generation_id='successor'")
    receipt, _ = claim(next_plan)
    assert receipt[0] == SwapStage.STALE and receipt[4] == 0
    receipt, (superseded,) = prepare(job.job_id, False)
    assert receipt == (0, 0, 0, 0, 1) and superseded["action"] == "supersede" and not superseded["needs_source"]
    assert json.loads(superseded["job_json"])["phase"] == "superseded"
    assert store.load(job.job_id).report == job.report
    assert storage.current() == "successor"


def test_noexcept_index_step_owns_batch_continuation_and_exact_generation(tmp_path):
    from pal.memory.swap_store import SwapJob
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_swap_store_driver" if build else None
    if driver is None or not driver.is_file():
        pytest.skip("native swap store driver not built")
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    store = SwapStore(storage)
    profile = {"model_name": "fixture"}
    job = SwapJob("job-index", "sqlite_vec_l3", "replacement", "initial", "candidate",
                  phase=SwapPhase.COMMITTED, profile=profile, report={"wide": 2**100})
    store.save(job)
    with storage.connection(write=True) as db:
        db.execute("INSERT INTO generations VALUES('candidate','stamp','stamp',NULL,0)")
        db.execute("INSERT INTO generation_bindings VALUES('candidate','replacement',?)", (json.dumps(profile),))
        db.execute("UPDATE memory_head SET generation_id='candidate'")

    def invoke(previous=None, *, pending=1, refreshed=1, error="", read_only=False):
        report = None if previous is None else dict(pending=pending, refreshed=refreshed, error=error, read_only=read_only)
        payload = dict(job_id=job.job_id, job_json="" if previous is None else previous["job_json"], report=report)
        command = [str(driver), str(tmp_path), str(int(SwapOperation.INDEX_STEP)), json.dumps(payload), "fixture-index", "0", "0"]
        if os.environ.get("PAL_NATIVE_SWAP_STORE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
        result = subprocess.run(command, text=True, capture_output=True, timeout=30)
        assert result.returncode != 99, result.stderr
        header, *data = result.stdout.splitlines()
        return tuple(map(int, header.split())), [json.loads(line) for line in data]

    receipt, (step,) = invoke()
    assert receipt == (0, 0, 0, 0, 1) and step["action"] == "batch"
    assert step["generation"] == "candidate" and step["provider"] == "replacement"
    assert store.load(job.job_id).phase is SwapPhase.INDEXING
    receipt, (continued,) = invoke(step)
    assert receipt == (0, 0, 0, 0, 0) and continued == step
    for kwargs, message in (({"pending": 0, "error": "provider failure"}, "provider failure"),
                            ({"pending": 0, "read_only": True}, "Memory index writer is unavailable"),
                            ({"refreshed": 0}, "Memory indexing made no progress")):
        receipt, (failed,) = invoke(step, **kwargs)
        assert receipt == (0, 0, 0, 0, 0) and failed["action"] == "failure" and message in failed["error"]
        assert not store.load(job.job_id).indexes_ready
    receipt, _ = invoke(step, pending=-1)
    assert receipt[0] == SwapStage.INPUT and receipt[4] == 0
    changed = store.load(job.job_id)
    changed.report["new"] = "other row"
    store.save(changed)
    receipt, _ = invoke(step, pending=0)
    assert receipt[0] == SwapStage.STALE and receipt[4] == 0
    _, (step,) = invoke()
    with storage.connection(write=True) as db:
        db.execute("UPDATE generation_bindings SET provider_id='wrong' WHERE generation_id='candidate'")
    receipt, _ = invoke(step, pending=0)
    assert receipt[0] == SwapStage.GUARD and receipt[2] == sqlite3.SQLITE_MISMATCH and receipt[4] == 0
    with storage.connection(write=True) as db:
        db.execute("UPDATE generation_bindings SET provider_id='replacement' WHERE generation_id='candidate'")
        db.execute("CREATE TRIGGER fail_index BEFORE UPDATE ON memory_swap_jobs BEGIN SELECT RAISE(ABORT,'fixture'); END")
    receipt, _ = invoke(step, pending=0)
    assert receipt[0] != SwapStage.COMPLETE and receipt[4] == 0
    assert store.load(job.job_id) == changed
    with storage.connection(write=True) as db:
        db.execute("DROP TRIGGER fail_index")
    receipt, (done,) = invoke(step, pending=0, refreshed=0)
    assert receipt == (0, 0, 0, 0, 1) and done["action"] == "finish"
    assert json.loads(done["job_json"])["report"] == changed.report
    assert store.load(job.job_id).indexes_ready
    receipt, (stopped,) = invoke()
    assert receipt == (0, 0, 0, 0, 0) and stopped["action"] == "stop"

    # A receipt from a replaced generation must never mark it complete.
    changed.phase = SwapPhase.INDEXING
    store.save(changed)
    _, (step,) = invoke()
    with storage.connection(write=True) as db:
        db.execute("UPDATE memory_head SET generation_id='initial'")
    receipt, (stopped,) = invoke(step, pending=0)
    assert receipt == (0, 0, 0, 0, 1) and stopped["action"] == "stop"
    assert store.load(job.job_id).phase is SwapPhase.SUPERSEDED
    assert storage.current() == "initial"


def test_noexcept_worker_failure_is_exact_and_reconciles_head(tmp_path):
    from pal.memory.swap_store import SwapJob
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_swap_store_driver" if build else None
    if driver is None or not driver.is_file():
        pytest.skip("native swap store driver not built")
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    store = SwapStore(storage)
    job = SwapJob("failure_custody", "sqlite_vec_l3", "sqlite_vec_l3", "prior", "initial",
                  phase=SwapPhase.INDEXING, report={"wide": 2**100})
    store.save(job)

    def row():
        with storage.connection() as db:
            return db.execute("SELECT state_json FROM memory_swap_jobs WHERE job_id=?", (job.job_id,)).fetchone()[0]

    def invoke(expected, error="provider failed"):
        # Operation 12 belongs to the independent C++ worker, not the
        # selected Python facade's operation enumeration.
        command = [str(driver), str(tmp_path), "12", json.dumps({"job_id": job.job_id, "job_json": expected, "error": error}), "fixture", "0", "0"]
        if os.environ.get("PAL_NATIVE_SWAP_STORE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
        value = subprocess.run(command, text=True, capture_output=True, timeout=30)
        assert value.returncode != 99, value.stderr
        header, *data = value.stdout.splitlines()
        return tuple(map(int, header.split())), [json.loads(line) for line in data]

    original = row()
    receipt, _ = invoke("")
    assert receipt[0] == SwapStage.INPUT and row() == original
    receipt, (failed,) = invoke(original)
    assert receipt == (0, 0, 0, 0, 1) and failed == {**asdict(job), "error": "provider failed"}
    assert store.load(job.job_id).report == job.report
    receipt, _ = invoke(original, "stale")
    assert receipt[0] == SwapStage.STALE and receipt[4] == 0
    assert row() != original
    paused = store.pause(job.job_id)
    receipt, _ = invoke(row())
    assert receipt[0] == SwapStage.GUARD and receipt[2] == sqlite3.SQLITE_AUTH
    assert store.load(job.job_id) == paused
    paused.paused = False
    store.save(paused)
    with storage.connection(write=True) as db:
        db.execute("INSERT INTO generations VALUES('new','fixture','fixture',NULL,0)")
        db.execute("INSERT INTO generation_bindings VALUES('new','sqlite_vec_l3','{}')")
        db.execute("UPDATE generations SET retired_at='fixture' WHERE generation_id='initial'")
        db.execute("UPDATE memory_head SET generation_id='new'")
    receipt, (superseded,) = invoke(row())
    assert receipt == (0, 0, 0, 0, 1) and superseded["phase"] == "superseded" and not superseded["error"]
    assert superseded["report"] == job.report and storage.current() == "new"


def test_noexcept_postpublication_claim_checks_actual_catalogue_binding(tmp_path):
    from pal.memory.swap_store import SwapJob
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_swap_store_driver" if build else None
    if driver is None or not driver.is_file():
        pytest.skip("native swap store driver not built")
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    store = SwapStore(storage)
    job = SwapJob("published_claim", "sqlite_vec_l3", "sqlite_vec_l3", "prior", "initial",
                  phase=SwapPhase.COMMITTED, paused=True, error="paused", profile={"model_name": "fixture"})
    store.save(job)
    with storage.connection(write=True) as db:
        db.execute("UPDATE generation_bindings SET profile_json=? WHERE generation_id='initial'", (json.dumps(job.profile),))

    def invoke(operation, payload):
        command = [str(driver), str(tmp_path), str(int(operation)), json.dumps(payload), "fixture", "0", "0"]
        result = subprocess.run(command, text=True, capture_output=True, timeout=30)
        header, *data = result.stdout.splitlines()
        return tuple(map(int, header.split())), [json.loads(line) for line in data]

    code, (plan,) = invoke(SwapOperation.LAUNCH_PREPARE, {"job_id": job.job_id, "resume": True})
    assert code == (0, 0, 0, 0, 0) and not plan["needs_source"]
    with storage.connection(write=True) as db:
        db.execute("UPDATE generation_bindings SET profile_json='{}' WHERE generation_id='initial'")
    claim = {"job_id": job.job_id, "resume": True, "head": plan["head"], "job_json": plan["job_json"],
             "target_provider": job.target_provider, "profile": job.profile}
    code, _ = invoke(SwapOperation.LAUNCH_CLAIM, claim)
    assert code[0] == SwapStage.GUARD and code[2] == sqlite3.SQLITE_MISMATCH and code[4] == 0
    assert store.load(job.job_id) == job
    with storage.connection(write=True) as db:
        db.execute("UPDATE generation_bindings SET profile_json=? WHERE generation_id='initial'", (json.dumps(job.profile),))
    code, (admitted,) = invoke(SwapOperation.LAUNCH_CLAIM, claim)
    assert code == (0, 0, 0, 0, 1) and not json.loads(admitted["job_json"])["paused"]


def test_noexcept_cold_recovery_selects_exact_current_job_and_reconciles_only_local_stale(tmp_path):
    from pal.memory.swap_store import SwapJob
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_swap_store_driver" if build else None
    if driver is None or not driver.is_file():
        pytest.skip("native swap store driver not built")
    storage = MemoryStorage(tmp_path)
    storage.create_initial()

    def invoke(operation=13, payload=""):
        command = [str(driver), str(tmp_path), str(int(operation)), payload, "fixture-recovery", "0", "0"]
        if os.environ.get("PAL_NATIVE_SWAP_STORE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
        result = subprocess.run(command, text=True, capture_output=True, timeout=30)
        assert result.returncode != 99, result.stderr
        header, *data = result.stdout.splitlines()
        return tuple(map(int, header.split())), [json.loads(line) for line in data]

    def rows():
        with storage.connection() as db:
            return db.execute("SELECT * FROM memory_swap_jobs ORDER BY job_id").fetchall()

    receipt, (empty,) = invoke()
    assert receipt == (0, 0, 0, 0, 0) and empty == {"selected": None, "superseded": [], "deferred": []}
    with storage.connection() as db:
        assert db.execute("SELECT 1 FROM sqlite_master WHERE name='memory_swap_jobs'").fetchone() is None
    store = SwapStore(storage)
    chosen = SwapJob("chosen", "sqlite_vec_l3", "sqlite_vec_l3", "prior", "initial", phase=SwapPhase.INDEXING,
                     error="interrupted", report={"wide": 2**100})
    paused = SwapJob("paused", "sqlite_vec_l3", "sqlite_vec_l3", "prior", "initial", phase=SwapPhase.COMMITTED, paused=True, error="paused")
    stale_a = SwapJob("stale-a", "sqlite_vec_l3", "replacement", "prior", "older", phase=SwapPhase.COMMITTED,
                     paused=True, error="old pause", report={"wide": 2**100})
    stale_b = SwapJob("stale-b", "sqlite_vec_l3", "replacement", "prior", "oldest", phase=SwapPhase.INDEXING)
    unpublished = SwapJob("unpublished", "sqlite_vec_l3", "replacement", "initial", "future", phase=SwapPhase.COPYING)
    foreign = SwapJob("foreign", "sqlite_vec_l3", "replacement", "prior", "foreign-candidate", phase=SwapPhase.READY, dreaming_run_id="foreign-run")
    mismatch = SwapJob("mismatch", "sqlite_vec_l3", "sqlite_vec_l3", "prior", "initial", phase=SwapPhase.COMMITTED, profile={"model_name": "wrong"})
    duplicate = SwapJob("duplicate", "sqlite_vec_l3", "sqlite_vec_l3", "prior", "initial", phase=SwapPhase.COMMITTED)
    for job in (chosen, paused, stale_a, stale_b, unpublished, foreign, mismatch, duplicate):
        store.save(job)
    before = rows()
    receipt, no_plan = invoke()
    assert receipt[0] == SwapStage.GUARD and receipt[2] == sqlite3.SQLITE_CONSTRAINT and receipt[4] == 0
    assert not no_plan and rows() == before
    duplicate.paused = True
    store.save(duplicate)
    with storage.connection(write=True) as db:
        raw = db.execute("SELECT state_json FROM memory_swap_jobs WHERE job_id='stale-b'").fetchone()[0]
        db.execute("UPDATE memory_swap_jobs SET state_json=? WHERE job_id='stale-b'", (raw[:-1] + ',"paused":false}',))
    corrupt = rows()
    receipt, _ = invoke()
    assert receipt[0] == SwapStage.READ and receipt[2] == sqlite3.SQLITE_CORRUPT and receipt[4] == 0 and rows() == corrupt
    with storage.connection(write=True) as db:
        db.execute("UPDATE memory_swap_jobs SET state_json=? WHERE job_id='stale-b'", (raw,))
    before = rows()
    with storage.connection(write=True) as db:
        db.execute("CREATE TRIGGER refuse_recovery BEFORE UPDATE ON memory_swap_jobs WHEN OLD.job_id='stale-b' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    receipt, _ = invoke()
    assert receipt[0] == SwapStage.WRITE and receipt[4] == 0 and rows() == before
    with storage.connection(write=True) as db:
        db.execute("DROP TRIGGER refuse_recovery")
    receipt, (plan,) = invoke()
    assert receipt == (0, 0, 0, 0, 1)
    selected = plan["selected"]
    assert selected["id"] == chosen.job_id and selected["head"] == "initial" and json.loads(selected["row"]) == asdict(chosen)
    assert set(plan["superseded"]) == {stale_a.job_id, stale_b.job_id}
    assert {item["id"]: item["reason"] for item in plan["deferred"]} == {"unpublished": 0, "foreign": 1, "mismatch": 2}
    for job in (chosen, paused, unpublished, foreign, mismatch, duplicate):
        assert store.load(job.job_id) == job
    for job in (stale_a, stale_b):
        superseded = store.load(job.job_id)
        assert superseded.phase is SwapPhase.SUPERSEDED and not superseded.paused and not superseded.error and superseded.report == job.report
    exact = {"job_id": chosen.job_id, "resume": False, "head": selected["head"], "job_json": selected["row"]}
    receipt, (prepared,) = invoke(SwapOperation.LAUNCH_PREPARE, json.dumps(exact))
    assert receipt == (0, 0, 0, 0, 0) and prepared["action"] == "run"
    refusal = {"job_id": chosen.job_id, "head": selected["head"], "job_json": selected["row"], "error": "provider identity unavailable"}
    with storage.connection(write=True) as db:
        db.execute("UPDATE generation_bindings SET profile_json=? WHERE generation_id='initial'", (json.dumps({"model_name": "changed"}),))
    receipt, _ = invoke(14, json.dumps(refusal))
    assert receipt[0] == SwapStage.GUARD and receipt[2] == sqlite3.SQLITE_MISMATCH and receipt[4] == 0
    assert store.load(chosen.job_id) == chosen
    with storage.connection(write=True) as db:
        db.execute("UPDATE generation_bindings SET profile_json='{}' WHERE generation_id='initial'")
    with storage.connection(write=True) as db:
        db.execute("CREATE TRIGGER refuse_recovery_error BEFORE UPDATE ON memory_swap_jobs WHEN OLD.job_id='chosen' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    receipt, _ = invoke(14, json.dumps(refusal))
    assert receipt[0] == SwapStage.WRITE and receipt[4] == 0 and store.load(chosen.job_id) == chosen
    with storage.connection(write=True) as db:
        db.execute("DROP TRIGGER refuse_recovery_error")
    receipt, (recorded,) = invoke(14, json.dumps(refusal))
    assert receipt == (0, 0, 0, 0, 1) and recorded == {**asdict(chosen), "error": "provider identity unavailable"}
    receipt, _ = invoke(14, json.dumps(refusal))
    assert receipt[0] == SwapStage.STALE and receipt[4] == 0
    assert store.load(chosen.job_id).report == chosen.report
    store.save(chosen)
    chosen.paused = True
    store.save(chosen)
    receipt, _ = invoke(SwapOperation.LAUNCH_PREPARE, json.dumps(exact))
    assert receipt[0] == SwapStage.STALE and receipt[4] == 0 and store.load(chosen.job_id) == chosen
    receipt, _ = invoke(14, json.dumps(refusal))
    assert receipt[0] == SwapStage.STALE and receipt[4] == 0 and store.load(chosen.job_id) == chosen
    chosen.paused = False
    store.save(chosen)
    with storage.connection(write=True) as db:
        db.execute("INSERT INTO generations VALUES('successor','fixture','fixture',NULL,0)")
        db.execute("INSERT INTO generation_bindings VALUES('successor','sqlite_vec_l3','{}')")
        db.execute("UPDATE generations SET retired_at='fixture' WHERE generation_id='initial'")
        db.execute("UPDATE memory_head SET generation_id='successor'")
    receipt, _ = invoke(SwapOperation.LAUNCH_PREPARE, json.dumps(exact))
    assert receipt[0] == SwapStage.STALE and receipt[4] == 0 and store.load(chosen.job_id) == chosen


def test_noexcept_prepublication_cold_selection_and_exact_failure(tmp_path):
    """Mixed pre/postpublication recovery shares the same exact slot."""
    from pal.memory.swap_store import SwapJob
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_swap_store_driver" if build else None
    if not driver or not driver.is_file():
        pytest.skip("native swap store driver not built")
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    store = SwapStore(storage)
    pre = SwapJob("prepub", "sqlite_vec_l3", "sqlite_vec_l3", "initial", "private", phase=SwapPhase.COPYING,
                  profile={"model_name": "changed"}, report={"wide": 2**100})
    post = SwapJob("postpub", "sqlite_vec_l3", "sqlite_vec_l3", "prior", "initial", phase=SwapPhase.COMMITTED)
    stale = SwapJob("old", "sqlite_vec_l3", "replacement", "prior", "retired", phase=SwapPhase.COMMITTED, paused=True)
    for job in (pre, post, stale):
        store.save(job)

    def invoke(operation, payload):
        raw = json.dumps(payload, ensure_ascii=False)
        command = [str(driver), str(tmp_path), str(int(operation)), raw, "fixture-recovery", "0", "0"]
        if os.environ.get("PAL_NATIVE_SWAP_STORE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
        result = subprocess.run(command, text=True, capture_output=True, timeout=30)
        assert result.returncode != 99, result.stderr
        header, *rows = result.stdout.splitlines()
        return tuple(map(int, header.split())), [json.loads(row) for row in rows]

    scope = {"provider": "sqlite_vec_l3", "notice_free": True}
    receipt, rows = invoke(13, scope)
    assert receipt[0] == SwapStage.GUARD and receipt[2] == sqlite3.SQLITE_CONSTRAINT and receipt[4] == 0 and not rows
    assert all(store.load(job.job_id) == job for job in (pre, post, stale))
    receipt, (plan,) = invoke(13, {**scope, "notice_free": False})
    assert receipt[4] == 1 and plan["selected"]["id"] == post.job_id
    assert plan["deferred"] == [{"id": pre.job_id, "reason": 3}]
    post.paused = True
    store.save(post)
    receipt, (plan,) = invoke(13, scope)
    assert receipt == (0, 0, 0, 0, 0) and plan["selected"]["needs_source"]
    chosen = plan["selected"]
    assert chosen["id"] == pre.job_id and chosen["head"] == "initial" and json.loads(chosen["row"]) == asdict(pre)
    error = {"job_id": pre.job_id, "head": chosen["head"], "job_json": chosen["row"], "error": "physical refusal"}
    receipt, (updated,) = invoke(14, error)
    assert receipt == (0, 0, 0, 0, 1) and updated == {**asdict(pre), "error": "physical refusal"}
    assert store.load(pre.job_id).report == pre.report and storage.current() == "initial"
    receipt, _ = invoke(14, error)
    assert receipt[0] == SwapStage.STALE and receipt[4] == 0
    _, (plan,) = invoke(13, scope)
    chosen = plan["selected"]
    changed = store.load(pre.job_id)
    changed.paused = True
    store.save(changed)
    receipt, _ = invoke(14, {**error, "job_json": chosen["row"]})
    assert receipt[0] == SwapStage.STALE and receipt[4] == 0
    assert store.load(pre.job_id) == changed


def test_noexcept_recovery_scope_pins_actual_index_provider_and_generation(tmp_path):
    from pal.memory.swap_store import SwapJob
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_swap_store_driver" if build else None
    if not driver or not driver.is_file():
        pytest.skip("native swap store driver not built")
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    provider = "fixture-alternate"
    profile = {"profile": "fixture"}
    with storage.connection(write=True) as db:
        db.execute("UPDATE generation_bindings SET provider_id=?,profile_json=? WHERE generation_id='initial'",
                   (provider, json.dumps(profile)))
    store = SwapStore(storage)
    pre = SwapJob("pre", provider, provider, "initial", "future", phase=SwapPhase.COPYING, profile=profile)
    post = SwapJob("post", "sqlite_vec_l3", provider, "prior", "initial", phase=SwapPhase.COMMITTED, profile=profile)
    stale = SwapJob("old", provider, "retired-provider", "prior", "retired", phase=SwapPhase.COMMITTED, paused=True)
    for job in (pre, post, stale):
        store.save(job)

    def invoke(op, value):
        command = [str(driver), str(tmp_path), str(op), json.dumps(value), "fixture-recovery", "0", "0"]
        if os.environ.get("PAL_NATIVE_SWAP_STORE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
        result = subprocess.run(command, text=True, capture_output=True, timeout=30)
        assert result.returncode in (0, 1), result.stderr
        header, *rows = result.stdout.splitlines()
        return tuple(map(int, header.split())), [json.loads(row) for row in rows]

    scope = {"provider": provider, "generation": "initial", "allow_prepublication": False, "notice_free": True}
    for bad in ({**scope, "provider": "sqlite_vec_l3"}, {**scope, "generation": "retired"}):
        receipt, rows = invoke(13, bad)
        assert receipt[0] == SwapStage.GUARD and receipt[2] == sqlite3.SQLITE_MISMATCH and receipt[4] == 0
        assert not rows and all(store.load(job.job_id) == job for job in (pre, post, stale))
    receipt, rows = invoke(13, {**scope, "allow_prepublication": True})
    assert receipt[0] == SwapStage.GUARD and receipt[2] == sqlite3.SQLITE_CONSTRAINT and receipt[4] == 0 and not rows
    receipt, (plan,) = invoke(13, scope)
    assert receipt == (0, 0, 0, 0, 1)
    chosen = plan["selected"]
    assert chosen["id"] == post.job_id and chosen["head"] == "initial" and json.loads(chosen["row"]) == asdict(post)
    assert plan["deferred"] == [{"id": pre.job_id, "reason": 0}]
    assert plan["superseded"] == [stale.job_id]
    error = {"job_id": post.job_id, "head": "initial", "job_json": chosen["row"], "error": "physical refusal"}
    receipt, (updated,) = invoke(14, error)
    assert receipt == (0, 0, 0, 0, 1) and updated == {**asdict(post), "error": "physical refusal"}


def test_noexcept_cross_provider_launch_claim_pins_source_provider(tmp_path):
    """A target description does not authorize a changed source binding."""
    from pal.memory.swap_store import SwapJob
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_swap_store_driver" if build else None
    if not driver or not driver.is_file():
        pytest.skip("native swap store driver not built")
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    source, target = "sqlite_vec_l3", "fixture-cross"
    profile = {"model_name": "target-fixture"}
    job = SwapJob("cross", source, target, "initial", "", phase=SwapPhase.PREPARING, profile=profile, paused=True)
    store = SwapStore(storage)
    store.save(job)

    def invoke(op, payload):
        command = [str(driver), str(tmp_path), str(int(op)), json.dumps(payload), "fixture-cross", "0", "0"]
        if os.environ.get("PAL_NATIVE_SWAP_STORE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
        result = subprocess.run(command, text=True, capture_output=True, timeout=30)
        assert result.returncode in (0, 1), result.stderr
        header, *rows = result.stdout.splitlines()
        return tuple(map(int, header.split())), [json.loads(row) for row in rows]

    code, (plan,) = invoke(SwapOperation.LAUNCH_PREPARE, {"job_id": job.job_id, "resume": True})
    assert code == (0, 0, 0, 0, 0) and plan["needs_source"]
    claim = {"job_id": job.job_id, "resume": True, "head": plan["head"], "job_json": plan["job_json"],
             "target_provider": target, "profile": profile}
    with storage.connection(write=True) as db:
        db.execute("UPDATE generation_bindings SET provider_id=? WHERE generation_id='initial'", (target,))
    receipt, rows = invoke(SwapOperation.LAUNCH_CLAIM, claim)
    assert receipt[0] == SwapStage.GUARD and receipt[2] == sqlite3.SQLITE_MISMATCH and receipt[4] == 0 and not rows
    assert store.load(job.job_id) == job
    with storage.connection(write=True) as db:
        db.execute("UPDATE generation_bindings SET provider_id=? WHERE generation_id='initial'", (source,))
    receipt, (admitted,) = invoke(SwapOperation.LAUNCH_CLAIM, claim)
    assert receipt == (0, 0, 0, 0, 1)
    assert not json.loads(admitted["job_json"])["paused"]
    error = {"job_id": job.job_id, "head": "initial", "job_json": admitted["job_json"], "error": "target physical refusal"}
    receipt, (updated,) = invoke(14, error)
    assert receipt == (0, 0, 0, 0, 1)
    assert updated["source_provider"] == source and updated["target_provider"] == target and updated["error"] == error["error"]


def test_noexcept_cold_cross_target_scope_separates_index_and_generation(tmp_path):
    from pal.memory.swap_store import SwapJob
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_swap_store_driver" if build else None
    if not driver or not driver.is_file():
        pytest.skip("native swap store driver not built")
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    source, target = "sqlite_vec_l3", "fixture-cross"
    store = SwapStore(storage)
    generation = SwapJob("cross", source, target, "initial", "", phase=SwapPhase.PREPARING, profile={"model_name":"target"})
    index = SwapJob("index", source, source, "prior", "initial", phase=SwapPhase.COMMITTED)
    stale = SwapJob("old", source, target, "prior", "retired", phase=SwapPhase.COMMITTED, paused=True)
    for job in (generation, index, stale):
        store.save(job)

    def invoke(value):
        command = [str(driver), str(tmp_path), "13", json.dumps(value), "fixture-cross-cold", "0", "0"]
        if os.environ.get("PAL_NATIVE_SWAP_STORE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
        result = subprocess.run(command, text=True, capture_output=True, timeout=30)
        assert result.returncode in (0,1), result.stderr
        header, *rows = result.stdout.splitlines()
        return tuple(map(int, header.split())), [json.loads(row) for row in rows]

    scope = {"provider": source, "generation": "initial", "allow_prepublication": True, "notice_free": True,
             "allow_index": False, "generation_targets": [target]}
    for invalid in ({**scope, "generation_targets": [target, target]}, {**scope, "generation_targets": ["invalid provider"]}):
        receipt, rows = invoke(invalid)
        assert receipt[0] == SwapStage.INPUT and not rows
    receipt, rows = invoke({**scope, "allow_index": True})
    assert receipt[0] == SwapStage.GUARD and receipt[2] == sqlite3.SQLITE_CONSTRAINT and receipt[4] == 0 and not rows
    assert all(store.load(job.job_id) == job for job in (generation,index,stale))
    receipt, (plan,) = invoke(scope)
    assert receipt == (0,0,0,0,1) and plan["selected"]["id"] == generation.job_id
    assert plan["superseded"] == [stale.job_id] and plan["deferred"] == [{"id": index.job_id, "reason":4}]
    assert plan["selected"]["needs_source"] and json.loads(plan["selected"]["row"]) == asdict(generation)
    receipt, (plan,) = invoke({**scope, "notice_free": False})
    assert receipt == (0,0,0,0,0) and plan["selected"] is None
    assert {item["id"]:item["reason"] for item in plan["deferred"]} == {generation.job_id:3, index.job_id:4}
    receipt, (plan,) = invoke({**scope, "generation_targets": []})
    assert receipt == (0,0,0,0,0) and plan["selected"] is None
    assert {item["id"]:item["reason"] for item in plan["deferred"]} == {generation.job_id:0, index.job_id:4}
