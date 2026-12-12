"""Exact native prepublication receipts and physical generation proof."""
from __future__ import annotations

import json
import os
from pathlib import Path
import sqlite3
import subprocess

import pytest

from pal.memory.contracts import L3CommitRequest, L3CorrectRequest
from pal.memory.embedding import HashingEmbedder
from pal.memory.service import MemoryService
from pal.memory.storage import MemoryStorage
from pal.memory.swap_state import SwapPhase
from pal.memory.swap_store import SwapStore
from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin


def test_native_precommit_owns_snapshot_replay_and_exact_fence_verification(tmp_path):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_swap_precommit_driver" if build else None
    if driver is None or not driver.is_file():
        pytest.skip("native precommit driver not built")
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    source = storage.open()
    service = MemoryService()
    provider = SQLiteVecL3Plugin(service, repository=source, embedder=HashingEmbedder())
    target = SQLiteVecL3Plugin(service, repository=storage.open(), provider_id="replacement", embedder=HashingEmbedder(dimension=16))
    store = SwapStore(storage)
    candidate = None
    def commit(title):
        return provider.commit(L3CommitRequest(kind="fact", title=title, summary=title, search_text=title))
    try:
        first = commit("first fixture")
        assert first.status == "ok"
        assert provider.correct(L3CorrectRequest(first.document_id, summary="corrected fixture")).status == "ok"
        job = store.create(provider.provider_id, target.provider_id, target.migration_identity, source_generation="initial")
        job.report = {"wide": 2**100}
        store.save(job)
        def invoke(action, target_id="", rows=None):
            command = [str(driver), str(tmp_path), str(action), job.job_id, "initial", target_id, "fixture-native"]
            if rows is not None:
                command.append(json.dumps(rows))
            if os.environ.get("PAL_NATIVE_SWAP_STORE_MEMCHECK") == "1":
                command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
            result = subprocess.run(command, text=True, capture_output=True, timeout=30)
            assert result.returncode != 99, result.stderr
            return json.loads(result.stdout)
        # Reservation and physical copy are separate effects. A lost
        # journal write cannot pretend the snapshot did not commit.
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER refuse_cursor BEFORE UPDATE ON memory_swap_jobs WHEN NEW.candidate_generation=OLD.candidate_generation AND json_extract(NEW.state_json,'$.cursor')<>json_extract(OLD.state_json,'$.cursor') BEGIN SELECT RAISE(ABORT,'fixture'); END")
        refused = invoke(0)
        assert refused["stage"] == 10 and refused["admission"]["extent"] == 1 and refused["effect"]["extent"] == 1
        assert refused["settlement"]["stage"] == 9 and refused["settlement"]["extent"] == 0
        incomplete = store.load(job.job_id)
        assert incomplete.phase is SwapPhase.COPYING and incomplete.cursor == 0 and storage.path(incomplete.candidate_generation).is_file()
        assert incomplete.report == job.report and storage.current() == "initial"
        with storage.connection(write=True) as db:
            db.execute("DROP TRIGGER refuse_cursor")
        captured = invoke(0)
        assert captured["stage"] == 0 and captured["admission"]["extent"] == captured["settlement"]["extent"] == captured["effect"]["extent"] == 1
        job = store.load(job.job_id)
        assert job.phase is SwapPhase.COPYING and job.cursor > 0 and job.candidate_generation != incomplete.candidate_generation and job.report == {"wide": 2**100}
        candidate_id = job.candidate_generation
        candidate = storage.open(candidate_id)
        refusal = invoke(1, candidate_id)
        assert refusal["stage"] == 6 and store.load(job.job_id).phase is SwapPhase.COPYING
        target.prepare_generation(candidate)
        copied = invoke(1, candidate_id)
        assert copied["stage"] == 0 and store.load(job.job_id).phase is SwapPhase.CATCHING_UP
        later = commit("later fixture")
        assert later.status == "ok"
        stale = invoke(3, candidate_id)
        assert stale["stage"] == 7 and stale["fence_joined"] and store.load(job.job_id).phase is SwapPhase.CATCHING_UP
        assert invoke(99, candidate_id)["stage"] == 9
        old_cursor = store.load(job.job_id).cursor
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER refuse_replay BEFORE UPDATE ON memory_swap_jobs WHEN json_extract(NEW.state_json,'$.cursor')<>json_extract(OLD.state_json,'$.cursor') BEGIN SELECT RAISE(ABORT,'fixture'); END")
        refused = invoke(2, candidate_id)
        assert refused["stage"] == 10 and refused["effect"]["extent"] == 1 and refused["settlement"]["extent"] == 0
        assert store.load(job.job_id).cursor == old_cursor and candidate.get_document(later.document_id)
        with storage.connection(write=True) as db:
            db.execute("DROP TRIGGER refuse_replay")
        replayed = invoke(2, candidate_id)
        assert replayed["stage"] == 0 and later.document_id in replayed["effect"]["documents"]
        target.prepare_generation(candidate, tuple(replayed["effect"]["documents"]))
        assert store.load(job.job_id).cursor > old_cursor
        row = candidate.database.execute_sql("SELECT fact_id,summary FROM memory_facts ORDER BY fact_id LIMIT 1").fetchone()
        candidate.database.execute_sql("UPDATE memory_facts SET summary='different' WHERE fact_id=?", (row[0],))
        mismatch = invoke(3, candidate_id)
        assert mismatch["stage"] == 8 and mismatch["fence_joined"] and store.load(job.job_id).phase is SwapPhase.CATCHING_UP
        candidate.database.execute_sql("UPDATE memory_facts SET summary=? WHERE fact_id=?", (row[1], row[0]))
        verified = invoke(3, candidate_id)
        assert verified["stage"] == 0 and verified["source"]["digest"] == verified["candidate"]["digest"] and verified["fence_joined"]
        durable = store.load(job.job_id)
        assert durable.phase is SwapPhase.READY and durable.verified_digest == durable.source_digest == verified["source"]["digest"]
        assert durable.report == {"wide": 2**100} and storage.current() == "initial"
        # Publication is a separate exact-fence native operation. It
        # refuses stale proof and incomplete lexical contributions before
        # seal, and reports a committed seal separately from failed CAS.
        rows = [list(row) + ["fixture tokens"] for row in candidate.database.execute_sql(
            "SELECT document_id,revision,document_json,successors_json,reason FROM memory_revisions WHERE archived=0").fetchall()]
        assert rows
        candidate.close()
        candidate = None
        assert invoke(98, candidate_id, rows)["stage"] == 2
        with sqlite3.connect(storage.path(candidate_id)) as conn:
            conn.execute("UPDATE memory_facts SET summary='postverify difference' WHERE fact_id=?", (row[0],))
        assert invoke(4, candidate_id, rows)["stage"] == 7
        with sqlite3.connect(storage.path(candidate_id)) as conn:
            conn.execute("UPDATE memory_facts SET summary=? WHERE fact_id=?", (row[1], row[0]))
        assert invoke(4, candidate_id, [])["stage"] == 8
        with sqlite3.connect(storage.path(candidate_id)) as conn:
            conn.execute("CREATE TRIGGER refuse_seal BEFORE DELETE ON memory_change_log BEGIN SELECT RAISE(ABORT,'fixture'); END")
        refused = invoke(4, candidate_id, rows)
        assert refused["stage"] == 10 and refused["seal"] == 0 and refused["settlement"] == 0, refused
        with sqlite3.connect(storage.path(candidate_id)) as conn:
            conn.execute("DROP TRIGGER refuse_seal")
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER refuse_publish BEFORE UPDATE ON memory_head BEGIN SELECT RAISE(ABORT,'fixture'); END")
        refused = invoke(4, candidate_id, rows)
        assert refused["stage"] == 11 and refused["seal"] == 1 and refused["settlement"] == 0 and refused["fence_joined"], refused
        assert storage.current() == "initial" and store.load(job.job_id).phase is SwapPhase.READY
        with storage.connection(write=True) as db:
            assert db.execute("SELECT count(*) FROM archive_records").fetchone()[0] == 0
            db.execute("DROP TRIGGER refuse_publish")
        published = invoke(4, candidate_id, rows)
        assert published["stage"] == 0 and published["seal"] == published["settlement"] == 1 and published["fence_joined"], published
        assert storage.current() == candidate_id and storage.active_provider_id() == target.provider_id
        durable = store.load(job.job_id)
        assert durable.phase is SwapPhase.COMMITTED and durable.report == {"wide": 2**100} and not durable.indexes_ready
        with storage.connection() as db:
            assert db.execute("SELECT count(*) FROM archive_records").fetchone()[0] == len(rows)

    finally:
        if candidate is not None:
            candidate.close()
        target.close()
        provider.close()


def test_native_reviewed_publication_binds_approval_and_rolls_back_catalogue(tmp_path):
    from pal.memory import change_capture

    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build or not (driver := Path(build) / "native_memory_swap_precommit_driver").is_file():
        pytest.skip("native precommit driver not built")
    storage = MemoryStorage(tmp_path)
    storage.create_initial()
    store = SwapStore(storage)
    source = storage.open()
    provider = SQLiteVecL3Plugin(MemoryService(), repository=source, embedder=HashingEmbedder())
    try:
        first = provider.commit(L3CommitRequest(kind="fact", title="before", summary="before", search_text="before"))
        assert first.status == "ok"
        assert storage.claim_generation_profile("initial", provider.provider_id, provider.migration_identity) == provider.migration_identity
        cursor = change_capture.cursor(source.database.connection())
        original = change_capture.content_digest(source.database.connection())
        candidate = storage.candidate(source)
        candidate_id = candidate.generation_id
        target = SQLiteVecL3Plugin(MemoryService(), repository=candidate, embedder=HashingEmbedder())
        try:
            assert target.correct(L3CorrectRequest(first.document_id, summary="reviewed change")).status == "ok"
            approved = change_capture.content_digest(candidate.database.connection())
            rows = [list(row) + ["fixture tokens"] for row in candidate.database.execute_sql(
                "SELECT document_id,revision,document_json,successors_json,reason FROM memory_revisions WHERE archived=0").fetchall()]
            assert original != approved and rows
        finally:
            target.close()
    finally:
        provider.close()

    report = {"generation_id": candidate_id, "outcome": "merged", "wide": 2**100}
    raw = json.dumps(report)
    with storage.connection(write=True) as db:
        db.execute("INSERT INTO dreaming_runs(run_id,status,source_generation,report_json,created_at,updated_at) "
                   "VALUES ('review','publishing','initial',?,'x','x')", (raw,))

    def invoke(*, run="review", receipt=raw, before=original, after=approved, position=cursor, lexical=rows):
        command = [str(driver), str(tmp_path), "5", "reviewed", "initial", candidate_id, "fixture-native",
                   json.dumps(lexical), run, receipt, before, after, str(position)]
        if os.environ.get("PAL_NATIVE_SWAP_STORE_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
        result = subprocess.run(command, text=True, capture_output=True, timeout=60)
        assert result.returncode in (0, 1), result.stderr or result.stdout
        return json.loads(result.stdout)

    assert invoke(after="z" * 64)["stage"] == 1
    with storage.connection(write=True) as db:
        db.execute("INSERT INTO memory_swap_jobs VALUES ('other','copying','initial',?,'{}','x')", (candidate_id,))
    collision = invoke()
    assert collision["stage"] == 3 and collision["seal"] is None
    with storage.connection(write=True) as db:
        db.execute("DELETE FROM memory_swap_jobs WHERE job_id='other'")
        wrong = json.dumps(dict(report, generation_id="different"))
        db.execute("UPDATE dreaming_runs SET report_json=?", (wrong,))
    assert invoke(receipt=wrong)["stage"] == 3
    with storage.connection(write=True) as db:
        db.execute("UPDATE dreaming_runs SET report_json=?", (raw,))
    assert invoke(run="other")["stage"] == 3
    assert invoke(receipt=json.dumps(dict(report, wide=2**100 + 1)))["stage"] == 3
    assert invoke(position=cursor + 1)["stage"] == 6
    assert invoke(before=approved)["stage"] == 6
    assert invoke(after=original)["stage"] == 7
    assert invoke(lexical=[])["stage"] == 8
    with storage.connection(write=True) as db:
        db.execute("CREATE TRIGGER refuse_publish BEFORE UPDATE ON memory_head BEGIN SELECT RAISE(ABORT,'fixture'); END")
    refused = invoke()
    assert refused["stage"] == 11 and refused["seal"] == 1 and refused["settlement"] == 0, refused
    assert storage.current() == "initial"
    with storage.connection(write=True) as db:
        assert db.execute("SELECT count(*) FROM memory_swap_jobs").fetchone()[0] == 0
        assert db.execute("SELECT count(*) FROM archive_records").fetchone()[0] == 0
        assert db.execute("SELECT status FROM dreaming_runs").fetchone()[0] == "publishing"
        db.execute("DROP TRIGGER refuse_publish")
    published = invoke()
    assert published["stage"] == 0 and published["seal"] == published["settlement"] == 1 and published["fence_joined"], published
    assert storage.current() == candidate_id and storage.active_provider_id() == provider.provider_id
    job = store.load("reviewed")
    assert job.phase is SwapPhase.COMMITTED and job.report == report and job.dreaming_run_id == "review"
    assert job.source_digest == original and job.verified_digest == approved
    with storage.connection() as db:
        assert tuple(db.execute("SELECT status,report_json FROM dreaming_runs").fetchone()) == ("completed", raw)
        assert db.execute("SELECT count(*) FROM archive_records").fetchone()[0] == len(rows)
