"""Unique native writer fence and common initial/swap sealing transaction."""
from __future__ import annotations

from contextlib import closing
import fcntl
import os
from pathlib import Path
import sqlite3
import subprocess

import pytest

from pal.memory.contracts import L3CommitRequest
from pal.memory.embedding import HashingEmbedder
from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
from pal.memory.native_fence import FenceExtent
from pal.memory.native_generation import GenerationExtent, GenerationStage, NativeMemoryGenerationError
from pal.memory.native_generation_lifecycle import ActiveFenceStage, NativeActiveFenceError
from pal.memory.service import MemoryService
from pal.memory.storage import MemoryStorage
from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin
from tests.test_native_live_bridge import native_module  # noqa: F401


def _guard(storage, generation="initial"):
    with closing(sqlite3.connect(storage.path(generation))) as db:
        return db.execute("SELECT writable FROM memory_generation_guard WHERE singleton=1").fetchone()[0]


def _log(storage, generation):
    with closing(sqlite3.connect(storage.path(generation))) as db:
        return db.execute("SELECT count(*) FROM memory_change_log").fetchone()[0]


def _seed(storage):
    storage.create_initial()
    with closing(storage.open()) as repo:
        repo.Fact.create(fact_id="fixture", summary="content")


def test_actual_native_repository_owns_writer_without_python_sql(native_module, tmp_path, monkeypatch):
    storage = MemoryStorage(tmp_path, catalogue_initializer=NativeMemoryCatalogueInitialization(native_module))
    _seed(storage)
    source = storage.open()
    def unexpected(*args, **kwargs):
        pytest.fail("native fence called portable catalogue mutation")
    with monkeypatch.context() as patched:
        for method in ("writer_lock", "set_frozen", "connection"):
            patched.setattr(MemoryStorage, method, unexpected)
        source.freeze()
        assert source.owns_write_fence and storage.is_frozen("initial")
        assert _guard(storage) == 0
        with pytest.raises(NativeActiveFenceError) as failure:
            storage.catalogue_initializer.lifecycle.acquire(tmp_path, "initial")
        assert failure.value.receipt.stage is ActiveFenceStage.LEASE
        # The actual old repository may be closed during published rebind.
        # Its native fence must still own the lock until the explicit join.
        source.close()
        assert source.owns_write_fence
        source.thaw()
        assert not source.owns_write_fence and not storage.is_frozen("initial")
        assert _guard(storage) == 1
    source.close()


def test_marker_failure_compensates_and_release_failure_is_recoverable(native_module, tmp_path):
    storage = MemoryStorage(tmp_path, catalogue_initializer=NativeMemoryCatalogueInitialization(native_module))
    _seed(storage)
    lifecycle = storage.catalogue_initializer.lifecycle
    with storage.connection(write=True) as db:
        db.execute("CREATE TRIGGER refuse_marker BEFORE INSERT ON memory_settings WHEN NEW.key='frozen_generation' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    with pytest.raises(NativeActiveFenceError) as failure:
        lifecycle.acquire(tmp_path, "initial")
    receipt = failure.value.receipt
    assert receipt.stage is ActiveFenceStage.MARKER
    assert receipt.guard is FenceExtent.COMMITTED and receipt.catalogue is FenceExtent.NOT_APPLIED
    assert receipt.restored is FenceExtent.COMMITTED and not receipt.held
    assert _guard(storage) == 1 and not storage.is_frozen("initial")
    with storage.connection(write=True) as db:
        db.execute("DROP TRIGGER refuse_marker")
        db.execute("CREATE TRIGGER refuse_clear BEFORE DELETE ON memory_settings WHEN OLD.key='frozen_generation' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    token = lifecycle.acquire(tmp_path, "initial")
    with pytest.raises(NativeActiveFenceError) as failure:
        token.release()
    assert failure.value.receipt.stage is ActiveFenceStage.MARKER
    assert failure.value.receipt.guard is FenceExtent.COMMITTED
    assert failure.value.receipt.catalogue is FenceExtent.NOT_APPLIED
    assert storage.is_frozen("initial") and _guard(storage) == 1
    with storage.connection(write=True) as db:
        db.execute("DROP TRIGGER refuse_clear")
    storage.recover_abandoned_fence()
    assert not storage.is_frozen("initial") and _guard(storage) == 1


def test_native_seal_clears_only_private_verified_generation(native_module, tmp_path):
    storage = MemoryStorage(tmp_path, catalogue_initializer=NativeMemoryCatalogueInitialization(native_module))
    _seed(storage)
    source = storage.open()
    try:
        before = _log(storage, "initial")
        assert before > 0
        candidate = storage.candidate(source)
        identity = candidate.generation_id
        candidate.close()
        receipt = storage.catalogue_initializer.lifecycle.seal(tmp_path, identity)
        assert receipt.candidate is GenerationExtent.COMMITTED
        assert _log(storage, identity) == 0 and _log(storage, "initial") == before
    finally:
        source.close()
    storage.catalogue_initializer.lifecycle.seal(tmp_path, "initial")
    assert _log(storage, "initial") == before


def test_retained_lifecycle_binding(native_module, tmp_path, monkeypatch):
    storage = MemoryStorage(tmp_path)
    _seed(storage)
    owner = NativeMemoryCatalogueInitialization(native_module).lifecycle
    monkeypatch.setattr(native_module, "GenerationFenceOwner", None)
    token = owner.acquire(tmp_path, "initial")
    token.release()
    with pytest.raises(RuntimeError, match="native memory generation lifecycle contract unavailable"):
        NativeMemoryCatalogueInitialization(native_module)


@pytest.mark.parametrize("kind", ["fence", "abandon", "marker", "clear", "busy", "seal", "invalid", "reader"])
def test_noexcept_generation_lifecycle_driver(tmp_path, kind):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_generation_lifecycle_driver" if build else None
    if driver is None or not driver.exists():
        pytest.skip("native generation lifecycle driver not built")
    store = MemoryStorage(tmp_path)
    _seed(store)
    memcheck = os.environ.get("PAL_NATIVE_GENERATION_LIFECYCLE_MEMCHECK") == "1"
    def run(command, generation, success):
        argv = [str(driver), command, str(tmp_path), generation]
        if memcheck:
            argv = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                    "--errors-for-leak-kinds=definite,indirect,possible", *argv]
        result = subprocess.run(argv, capture_output=True, text=True, timeout=40)
        assert result.returncode == (0 if success else 1), result.stderr
        if memcheck:
            assert "ERROR SUMMARY: 0 errors" in result.stderr
        return [list(map(int, line.split())) for line in result.stdout.splitlines()]
    if kind in ("seal", "invalid", "reader"):
        with closing(store.open()) as source:
            provider = SQLiteVecL3Plugin(MemoryService(), repository=source, embedder=HashingEmbedder())
            provider.commit(L3CommitRequest(kind="fact", title="fixture", summary="vector content", search_text="vector"))
            provider.refresh_indexes()
            candidate = store.candidate(source)
            generation = candidate.generation_id
            before = _log(store, generation)
            if kind == "reader":
                try:
                    assert run("seal", generation, False)[0][0] == GenerationStage.LOCK
                finally:
                    candidate.close()
                return
            candidate.close()
            if kind == "invalid":
                with closing(sqlite3.connect(store.path(generation))) as db, db:
                    db.execute("DELETE FROM memory_embedding_space")
            result = run("seal", generation, kind == "seal")[0]
            assert result[3] == 0
            if kind == "seal":
                assert result[4] == GenerationExtent.COMMITTED and _log(store, generation) == 0
            else:
                assert result[0] == GenerationStage.VERIFY and result[4] == GenerationExtent.NOT_APPLIED
                assert _log(store, generation) == before
        return
    if kind == "marker":
        with store.connection(write=True) as db:
            db.execute("CREATE TRIGGER refuse_marker BEFORE INSERT ON memory_settings WHEN NEW.key='frozen_generation' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    elif kind == "clear":
        with store.connection(write=True) as db:
            db.execute("CREATE TRIGGER refuse_clear BEFORE DELETE ON memory_settings WHEN OLD.key='frozen_generation' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    elif kind == "busy":
        lock = (store.path("initial").parent / "writer.lock").open("a+b")
        with lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            assert run("fence", "initial", False)[0][0] == ActiveFenceStage.LEASE
        return
    receipt = run("abandon" if kind == "abandon" else "fence", "initial", kind in ("fence", "abandon"))
    assert not any(row[3] for row in receipt)
    if kind == "marker":
        assert receipt[0][5:9] == [1, 0, 1, 0]
        assert not store.is_frozen("initial") and _guard(store) == 1
    elif kind == "clear":
        assert receipt[-1][5:9] == [1, 0, 0, 0]
        assert store.is_frozen("initial") and _guard(store) == 1
    elif kind == "abandon":
        assert store.is_frozen("initial") and _guard(store) == 0
    else:
        assert not store.is_frozen("initial") and _guard(store) == 1
