"""Native initial population and CAS publication, independent portable oracle."""
from __future__ import annotations

import asyncio
from contextlib import closing
import fcntl
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
from pal.memory.native_generation import (
    GenerationExtent, GenerationStage, NativeMemoryGeneration, NativeMemoryGenerationError,
)
from pal.memory.storage import MemoryStorage
from tests.test_native_live_bridge import native_module  # noqa: F401


def _storage(root, module):
    return MemoryStorage(root, catalogue_initializer=NativeMemoryCatalogueInitialization(module),
                         generation_owner=NativeMemoryGeneration(module))


def _prepare(root, module):
    root.mkdir(exist_ok=True)
    storage = _storage(root, module)
    assert storage.initialize() is None
    storage.open("migrated").close()
    return storage


def _source(root, *, with_space=True):
    root.mkdir()
    store = MemoryStorage(root)
    store.create_initial()
    with closing(store.open()) as repo:
        repo.Fact.create(fact_id="a", summary="Explicit interfaces", search_text="中文 explicit interfaces",
                         payload_blob={"arbitrary": ["value", 1]})
        repo.Case.create(case_id="b", summary="case data")
        repo.Topic.create(topic_id="t", document_id="fact:a", topic="API", normalized_topic="api")
        repo.Embedding.create(embedding_id="a:primary", document_id="fact:a",
                              model_name="fixture", source_text_hash="source", index_status="ready")
        repo.Vector.create(embedding_id="a:primary", dimension=2, vector_blob=b"\0\0\x80?\0\0\0@")
        db = repo.database.connection()
        if with_space:
            db.execute("INSERT INTO memory_embedding_space VALUES(1,?,2)", (json.dumps({
                "provider_id": "ollama_local_embedding", "model_name": "fixture",
                "model_revision": None, "text_processing_version": "search_text_v1",
            }),))
            db.execute("INSERT INTO memory_embedding_configuration VALUES(1,'{}')")
        db.execute("INSERT INTO memory_mutations VALUES('m','hash','fact:a')")
        db.execute("INSERT INTO memory_revisions VALUES('fact:a',1,'{}','[]','fixture',0)")
        db.execute("INSERT INTO memory_batch_receipts VALUES('receipt','hash','[]')")
    return store.path("initial")


def _legacy_migrate(root, source):
    legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not legacy:
        assert MemoryStorage(root).migrate(source) == "migrated"
        return
    assert subprocess.check_output(["git", "-C", legacy, "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    code = "from pathlib import Path; from pal.memory.storage import MemoryStorage; import sys; assert MemoryStorage(Path(sys.argv[1])).migrate(Path(sys.argv[2])) == 'migrated'"
    subprocess.run([sys.executable, "-c", code, str(root), str(source)], cwd=legacy,
                   env={**os.environ, "PYTHONPATH": str(Path(legacy) / "src")}, check=True, timeout=30)


def _rows(path, table):
    with closing(sqlite3.connect(path)) as db:
        return db.execute(f"SELECT * FROM {table} ORDER BY 1").fetchall()


@pytest.mark.parametrize("with_space", [True, False])
def test_initial_import_matches_portable_oracle(native_module, tmp_path, monkeypatch, with_space):
    source = _source(tmp_path / "source", with_space=with_space)
    before = source.read_bytes()
    legacy = tmp_path / "legacy"
    legacy.mkdir()
    _legacy_migrate(legacy, source)
    native = tmp_path / "native"
    native.mkdir()
    storage = _storage(native, native_module)
    def unexpected(*args):
        pytest.fail("native path used portable seal")
    monkeypatch.setattr(MemoryStorage, "seal", unexpected)
    assert storage.migrate(source) == "migrated"
    assert storage.migrate(source) == "migrated"
    assert source.read_bytes() == before
    target, oracle = storage.path("migrated"), MemoryStorage(legacy).path("migrated")
    for table in ("memory_facts", "memory_cases", "memory_topics", "memory_embeddings",
                  "memory_embedding_vec", "memory_mutations", "memory_revisions", "memory_batch_receipts",
                  "memory_embedding_configuration", "memory_change_log", "memories_fts"):
        assert _rows(target, table) == _rows(oracle, table), table
    assert [(a, json.loads(b), c) for a, b, c in _rows(target, "memory_embedding_space")] == [
        (a, json.loads(b), c) for a, b, c in _rows(oracle, "memory_embedding_space")]
    for table in ("memory_head", "generation_bindings", "memory_settings"):
        assert _rows(storage.catalog_path, table) == _rows(MemoryStorage(legacy).catalog_path, table)


def test_defaults_and_rollback_and_retry(native_module, tmp_path):
    store = _prepare(tmp_path / "native", native_module)
    source = tmp_path / "old.sqlite"
    with closing(sqlite3.connect(source)) as db, db:
        db.execute("CREATE TABLE memory_facts(fact_id TEXT PRIMARY KEY,summary TEXT)")
        db.execute("INSERT INTO memory_facts VALUES('a','first')")
        db.execute("CREATE TABLE memory_topics(topic_id TEXT PRIMARY KEY)")
    owner = store.generation_owner
    with pytest.raises(NativeMemoryGenerationError) as result:
        owner.import_legacy(store.root.parent, source)
    assert result.value.receipt.stage is GenerationStage.COPY
    assert result.value.receipt.candidate is GenerationExtent.NOT_APPLIED
    assert _rows(store.path("migrated"), "memory_facts") == []
    with closing(sqlite3.connect(source)) as db, db:
        db.execute("DROP TABLE memory_topics")
    assert store.migrate(source) == "migrated"
    with closing(store.open(read_only=True)) as repo:
        row = repo.get_fact("a")
        assert row.content_revision == 1 and row.payload_blob == {} and row.summary == "first"
    with pytest.raises(NativeMemoryGenerationError) as result:
        owner.import_legacy(store.root.parent, source)
    assert result.value.receipt.stage is GenerationStage.CATALOGUE
    assert result.value.receipt.candidate is GenerationExtent.NOT_APPLIED


def test_publication_refuses_live_candidate_and_mixed_space(native_module, tmp_path):
    root = tmp_path / "native"
    store = _prepare(root, native_module)
    source = _source(tmp_path / "source")
    owner = store.generation_owner
    owner.import_legacy(root, source)
    with closing(store.open("migrated")) as repo:
        with pytest.raises(NativeMemoryGenerationError) as result:
            owner.publish_initial(root, "migrated", source)
        assert result.value.receipt.stage is GenerationStage.LOCK
        repo.database.execute_sql("UPDATE memory_embedding_vec SET dimension=3")
    with pytest.raises(NativeMemoryGenerationError) as result:
        owner.publish_initial(root, "migrated", source)
    assert result.value.receipt.stage is GenerationStage.VERIFY
    assert result.value.receipt.candidate is GenerationExtent.NOT_APPLIED
    assert store.initialize() is None
    assert store.migrate(source) == "migrated"


def test_create_initial_native(native_module, tmp_path, monkeypatch):
    def unexpected(*args):
        pytest.fail("portable seal called")
    monkeypatch.setattr(MemoryStorage, "seal", unexpected)
    storage = _storage(tmp_path, native_module)
    assert storage.create_initial() == storage.create_initial() == "initial"
    assert _rows(storage.catalog_path, "memory_head") == [(1, "initial")]


@pytest.mark.parametrize("partial", ["catalogue", "candidate"])
def test_actual_native_startup_resumes_unpublished_import(native_module, tmp_path, monkeypatch, partial):
    from tests.legacy_host.service import compose_runtime
    from tests.legacy_host.native_profile import _PILOTS
    from pal.wizard import WizardService
    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)
    root = tmp_path / "runtime"
    wizard = WizardService()
    provisioned = wizard.provision_stub_runtime(root)
    storage = _storage(root, native_module)
    assert storage.initialize() is None
    if partial == "candidate":
        storage.open("migrated").close()
        storage.generation_owner.import_legacy(root, provisioned.registration.runtime.db_path)
    def unexpected(*args):
        pytest.fail("startup used portable seal")
    monkeypatch.setattr(MemoryStorage, "seal", unexpected)
    async def run():
        handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                                 database=provisioned.database, native_core=True)
        try:
            assert storage.current() == "migrated"
        finally:
            await handle.stop_async()
    asyncio.run(run())


@pytest.mark.parametrize("kind", ["complete", "malformed", "locked", "same_source"])
def test_exception_disabled_generation_driver(tmp_path, kind):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_generation_driver" if build else None
    if driver is None or not driver.is_file():
        pytest.skip("native generation driver not built")
    store = MemoryStorage(tmp_path)
    store.initialize()
    store.open("migrated").close()
    source = tmp_path / "source.sqlite"
    with closing(sqlite3.connect(source)) as db, db:
        db.execute("CREATE TABLE memory_facts(fact_id TEXT PRIMARY KEY,summary TEXT)")
        db.execute("INSERT INTO memory_facts VALUES('a','first')")
        if kind == "malformed":
            db.execute("CREATE TABLE memory_topics(topic_id TEXT PRIMARY KEY)")
    lock = None
    if kind == "locked":
        lock = (store.path("migrated").parent / "readers.lock").open("rb")
        fcntl.flock(lock, fcntl.LOCK_SH)
    if kind == "same_source":
        source = store.path("migrated")
    def run(args, success):
        command = [str(driver), *map(str, args)]
        if os.environ.get("PAL_NATIVE_GENERATION_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", *command]
        result = subprocess.run(command, capture_output=True, text=True, timeout=30)
        assert result.returncode == (0 if success else 1), result.stderr
        if os.environ.get("PAL_NATIVE_GENERATION_MEMCHECK") == "1":
            assert "ERROR SUMMARY: 0 errors" in result.stderr
        return result.stdout.split()
    try:
        receipt = run(["import", tmp_path, source, "stamp"], kind == "complete")
        assert receipt[3:6] == (["0", "1", "0"] if kind == "complete" else ["0", "0", "0"])
        if kind == "complete":
            with closing(store.open("migrated")) as repo:
                repo.rebuild_fts_indexes()
            receipt = run(["publish", tmp_path, "migrated", "stamp", source], True)
            assert receipt[3:6] == ["0", "1", "1"]
            assert store.current() == "migrated"
            run(["publish", tmp_path, "migrated", "stamp", source], False)
    finally:
        if lock:
            lock.close()
