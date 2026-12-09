"""Exact native prepublication receipts and physical generation proof."""
from __future__ import annotations

import json
import os
from pathlib import Path
import sqlite3
import subprocess

import pytest

from pal.memory.contracts import L3CommitRequest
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
        assert commit("first fixture").status == "ok"
        job = store.create(provider.provider_id, target.provider_id, target.migration_identity, source_generation="initial")
        job.report = {"wide": 2**100}
        store.save(job)
        def invoke(action, target_id=""):
            command = [str(driver), str(tmp_path), str(action), job.job_id, "initial", target_id, "fixture-native"]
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
    finally:
        if candidate is not None:
            candidate.close()
        target.close()
        provider.close()
