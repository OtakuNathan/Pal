"""Actual native embedding publication under the existing offline data owner."""
from __future__ import annotations

from contextlib import closing
import fcntl
import json
import sqlite3

import pytest

from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
from pal.memory.native_generation import GenerationExtent
from pal.memory.native_generation_reindex import NativeGenerationReindexError, Stage
from pal.memory.native_generation_lifecycle import ActiveFenceStage
from pal.memory.storage import MemoryStorage
from tests.test_native_live_bridge import native_module  # noqa: F401

PROFILE = {"provider_id": "fixture", "model_name": "target", "model_revision": None,
           "text_processing_version": "search_text_v1"}


def _storage(root, module):
    storage = MemoryStorage(root, catalogue_initializer=NativeMemoryCatalogueInitialization(module) if module else None)
    storage.create_initial()
    with closing(storage.open()) as repo:
        repo.Fact.create(fact_id="fixture", summary="original", search_text="original")
        repo.database.execute_sql("INSERT INTO memory_revisions VALUES('historical',1,'{}','[]','fixture',0)")
        storage.pin("reader")
    return storage


def _candidate(storage):
    with closing(storage.open(read_only=True)) as source:
        repo = storage.candidate(source)
    repo.database.execute_sql("INSERT OR REPLACE INTO memory_embedding_space VALUES(1,?,NULL)", (json.dumps(PROFILE),))
    return repo


def _guard(storage, generation):
    with closing(sqlite3.connect(storage.path(generation))) as db:
        return db.execute("SELECT writable FROM memory_generation_guard WHERE singleton=1").fetchone()[0]


@pytest.mark.parametrize("native", [False, True])
def test_reindex_publication_parity_and_source_pin(native_module, tmp_path, monkeypatch, native):
    storage = _storage(tmp_path, native_module if native else None)
    repo = _candidate(storage)
    identity = repo.generation_id
    try:
        with monkeypatch.context() as p:
            if native:
                p.setattr(storage, "connection", lambda **kw: pytest.fail("native reindex used portable catalogue SQL"))
                p.setattr(storage, "seal", lambda *args: pytest.fail("native reindex used an independent seal"))
            storage.publish_reindexed(repo, source_generation="initial", profile=PROFILE)
        assert storage.current() == identity
        assert storage.pinned("reader") == "initial"
        assert storage.generation_profile(identity) == PROFILE
        assert storage.provider_for_generation(identity) == storage.provider_for_generation("initial")
        assert storage.is_retired("initial") and not storage.is_frozen("initial")
        if native:
            assert _guard(storage, "initial") == 0
        with closing(storage.open("initial", read_only=True)) as original:
            assert original.get_document("fact:fixture")["summary"] == "original"
        with closing(storage.open()) as published:
            assert published.get_document("fact:fixture")["summary"] == "original"
    finally:
        repo.close()


@pytest.mark.parametrize("cause", ["content", "revision", "profile", "busy", "trigger"])
def test_refused_reindex_preserves_old_generation_and_fence(native_module, tmp_path, cause):
    storage = _storage(tmp_path, native_module)
    repo = _candidate(storage)
    identity = repo.generation_id
    lock = None
    profile = PROFILE
    if cause == "content":
        repo.Fact.update(summary="unexpected").where(repo.Fact.fact_id == "fixture").execute()
    elif cause == "revision":
        repo.database.execute_sql("UPDATE memory_revisions SET revision=2")
    elif cause == "profile":
        profile = {**PROFILE, "model_name": "different"}
    elif cause == "busy":
        lock = (storage.path(identity).parent / "readers.lock").open("rb")
        fcntl.flock(lock, fcntl.LOCK_SH)
    elif cause == "trigger":
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER refuse_publish BEFORE UPDATE ON memory_head BEGIN SELECT RAISE(ABORT,'fixture'); END")
    try:
        with pytest.raises(NativeGenerationReindexError) as failure:
            storage.publish_reindexed(repo, source_generation="initial", profile=profile)
        receipt = failure.value.receipt
        assert receipt.stage is (Stage.LEASE if cause == "busy" else Stage.WRITE if cause == "trigger" else Stage.VERIFY)
        assert receipt.catalogue is GenerationExtent.NOT_APPLIED
        assert receipt.candidate is (GenerationExtent.COMMITTED if cause == "trigger" else GenerationExtent.NOT_APPLIED)
        assert receipt.acquired.held and receipt.released.stage is ActiveFenceStage.COMPLETE
        assert storage.current() == "initial" and storage.pinned("reader") == "initial"
        assert not storage.is_frozen("initial") and _guard(storage, "initial") == 1
        assert not storage.is_published(identity)
    finally:
        if lock:
            lock.close()
        repo.close()
    if cause == "trigger":
        with storage.connection(write=True) as db:
            db.execute("DROP TRIGGER refuse_publish")
        with closing(storage.open(identity)) as candidate:
            storage.publish_reindexed(candidate, source_generation="initial", profile=PROFILE)
        assert storage.current() == identity


def test_committed_reindex_release_refusal_requires_recovery(native_module, tmp_path):
    storage = _storage(tmp_path, native_module)
    with closing(_candidate(storage)) as repo:
        identity = repo.generation_id
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER refuse_clear BEFORE DELETE ON memory_settings WHEN OLD.key='frozen_generation' BEGIN SELECT RAISE(ABORT,'fixture'); END")
        with pytest.raises(NativeGenerationReindexError) as failure:
            storage.publish_reindexed(repo, source_generation="initial", profile=PROFILE)
        receipt = failure.value.receipt
        assert receipt.stage is Stage.RELEASE
        assert receipt.candidate is receipt.catalogue is GenerationExtent.COMMITTED
        assert receipt.released.stage is ActiveFenceStage.MARKER
        assert storage.current() == identity and storage.is_frozen("initial")
        assert _guard(storage, "initial") == 0
    with storage.connection(write=True) as db:
        db.execute("DROP TRIGGER refuse_clear")
    storage.recover_abandoned_fence()
    assert not storage.is_frozen("initial") and _guard(storage, "initial") == 0
    assert storage.current() == identity and storage.pinned("reader") == "initial"


@pytest.mark.parametrize("cause", ["publish", "profile", "trigger", "release"])
def test_noexcept_generation_reindex_driver(tmp_path, cause):
    import os
    from pathlib import Path
    import subprocess

    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_generation_reindex_driver" if build else None
    if driver is None or not driver.is_file():
        pytest.skip("native generation reindex driver not built")
    storage = _storage(tmp_path, None)
    with closing(_candidate(storage)) as repo:
        identity = repo.generation_id
    profile = {**PROFILE, "model_name": "different"} if cause == "profile" else PROFILE
    if cause == "trigger":
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER refuse_publish BEFORE UPDATE ON memory_head BEGIN SELECT RAISE(ABORT,'fixture'); END")
    if cause == "release":
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER refuse_clear BEFORE DELETE ON memory_settings WHEN OLD.key='frozen_generation' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    command = [str(driver), str(tmp_path), "initial", identity, json.dumps(profile), "fixture"]
    memcheck = os.environ.get("PAL_NATIVE_REINDEX_MEMCHECK") == "1"
    if memcheck:
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", *command]
    result = subprocess.run(command, capture_output=True, text=True, timeout=40)
    assert result.returncode == (0 if cause == "publish" else 1), result.stderr
    if memcheck:
        assert "ERROR SUMMARY: 0 errors" in result.stderr
    stage, system, code, cleanup, candidate, catalogue, acquired, released = map(int, result.stdout.split())
    assert not system and not cleanup
    assert stage == {"publish": Stage.COMPLETE, "profile": Stage.VERIFY, "trigger": Stage.WRITE, "release": Stage.RELEASE}[cause]
    committed = cause in ("publish", "release")
    assert catalogue == (GenerationExtent.COMMITTED if committed else GenerationExtent.NOT_APPLIED)
    assert candidate == (GenerationExtent.NOT_APPLIED if cause == "profile" else GenerationExtent.COMMITTED)
    assert storage.current() == (identity if committed else "initial")
    assert _guard(storage, "initial") == (0 if committed else 1)
    assert storage.pinned("reader") == "initial"
    assert acquired == ActiveFenceStage.COMPLETE
    assert released == (ActiveFenceStage.MARKER if cause == "release" else ActiveFenceStage.COMPLETE)
