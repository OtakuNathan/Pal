"""Native catalogue observations and one-time profile claims against portable semantics."""
from __future__ import annotations

from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from pal.memory.native_catalogue import (
    CatalogueExtent, CatalogueQuery, MetadataStage, NativeCatalogueMetadataError, NativeMemoryCatalogueInitialization,
)
from pal.memory.storage import MemoryStorage
from tests.test_native_live_bridge import native_module  # noqa: F401


PROFILE = {"provider_id": "fixture", "model_revision": None, "model_name": "中文 model", "text_processing_version": "v1"}


def _prepare(root):
    storage = MemoryStorage(root)
    storage.create_initial()
    with storage.connection(write=True) as db:
        db.execute("INSERT INTO generations VALUES ('retired','stamp','stamp','retired',0)")
        db.execute("INSERT INTO generations VALUES ('candidate','stamp',NULL,NULL,0)")
        db.execute("INSERT INTO generation_bindings VALUES ('retired','other','{\"model_name\":\"old\"}')")
        db.execute("INSERT INTO memory_settings VALUES ('frozen_generation','initial')")
        db.execute("CREATE TABLE memory_swap_jobs(candidate_generation TEXT, phase TEXT, state_json TEXT)")
        db.execute("INSERT INTO memory_swap_jobs VALUES ('candidate','indexing','{\"indexes_ready\":false}')")
        db.execute("INSERT INTO memory_swap_jobs VALUES ('retired','committed','{\"indexes_ready\":true}')")
    return storage


def _exercise(storage):
    rows = []
    rows.append(storage.current())
    rows.append(storage.committed_binding())
    for identity in ("initial", "retired", "candidate", "absent"):
        rows.append([storage.is_frozen(identity), storage.is_retired(identity), storage.is_published(identity),
                     storage.provider_for_generation(identity), storage.generation_profile(identity),
                     storage.indexing_pending(identity)])
    rows.append(storage.claim_generation_profile("absent", "sqlite_vec_l3", PROFILE))
    rows.append(storage.claim_generation_profile("initial", "wrong", PROFILE))
    rows.append(storage.claim_generation_profile("initial", "sqlite_vec_l3", PROFILE))
    rows.append(storage.claim_generation_profile("initial", "sqlite_vec_l3", {"model_name": "replacement"}))
    rows.append(storage.claim_generation_profile("retired", "wrong", PROFILE))
    rows.append(storage.generation_profile("initial"))
    return rows


def test_catalogue_metadata_actual_owner_parity(native_module, tmp_path, monkeypatch):
    legacy, native = tmp_path / "legacy", tmp_path / "native"
    _prepare(legacy)
    _prepare(native)
    old = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if old:
        assert subprocess.check_output(["git", "-C", old, "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
        # Import the independent reference storage, not the current checkout's
        # native facade. This script is only a fixed fixture business sequence.
        code = '''
import json,sys
from pathlib import Path
from pal.memory.storage import MemoryStorage
storage=MemoryStorage(Path(sys.argv[1]))
profile=json.loads(sys.argv[2])
rows=[storage.current(),(storage.current(),storage.active_provider_id())]
for identity in ("initial","retired","candidate","absent"):
    rows.append([storage.is_frozen(identity),storage.is_retired(identity),storage.is_published(identity),
                 storage.provider_for_generation(identity),storage.generation_profile(identity),storage.indexing_pending(identity)])
rows += [storage.claim_generation_profile("absent","sqlite_vec_l3",profile),
         storage.claim_generation_profile("initial","wrong",profile),
         storage.claim_generation_profile("initial","sqlite_vec_l3",profile),
         storage.claim_generation_profile("initial","sqlite_vec_l3",{"model_name":"replacement"}),
         storage.claim_generation_profile("retired","wrong",profile),storage.generation_profile("initial")]
print(json.dumps(rows))
'''
        expected = json.loads(subprocess.check_output([sys.executable, "-c", code, str(legacy), json.dumps(PROFILE)],
                                     cwd=old, env={**os.environ, "PYTHONPATH": str(Path(old) / "src")}, timeout=30))
    else:
        expected = json.loads(json.dumps(_exercise(MemoryStorage(legacy))))
    native_store = MemoryStorage(native, catalogue_initializer=NativeMemoryCatalogueInitialization(native_module))
    def unexpected(*args, **kwargs):
        pytest.fail("native catalogue query returned to Python SQL")
    with monkeypatch.context() as patched:
        patched.setattr(MemoryStorage, "connection", unexpected)
        assert json.loads(json.dumps(_exercise(native_store))) == expected
    for root in (legacy, native):
        with closing(sqlite3.connect(MemoryStorage(root).catalog_path)) as db:
            assert db.execute("SELECT profile_json FROM generation_bindings WHERE generation_id='initial'").fetchone() == (
                json.dumps(PROFILE, sort_keys=True),)


def test_native_metadata_failure_boundaries(native_module, tmp_path):
    owner = NativeMemoryCatalogueInitialization(native_module)
    root = tmp_path / "runtime"
    root.mkdir()
    with pytest.raises(NativeCatalogueMetadataError) as result:
        owner.query(root, CatalogueQuery.HEAD)
    assert result.value.receipt.stage is MetadataStage.OPEN and not (root / "memory").exists()
    owner.initialize(root)
    assert not owner.query(root, CatalogueQuery.HEAD).present
    with pytest.raises(RuntimeError, match="not been initialized"):
        owner.committed_binding(root)
    store = MemoryStorage(root)
    store.create_initial()
    # The optional swap table is absent on a new catalogue.
    assert not owner.query(root, CatalogueQuery.INDEXING, "initial").flag
    # Profiles are independent local metadata, unrelated observations should
    # not scan or parse them.
    with store.connection(write=True) as db:
        db.execute("UPDATE generation_bindings SET profile_json='malformed'")
    assert owner.committed_binding(root) == ("initial", "sqlite_vec_l3")
    assert not owner.query(root, CatalogueQuery.RETIRED, "initial").flag
    with pytest.raises(NativeCatalogueMetadataError) as result:
        owner.query(root, CatalogueQuery.PROFILE, "initial")
    assert result.value.receipt.stage is MetadataStage.READ
    with store.connection(write=True) as db:
        db.execute("UPDATE generation_bindings SET profile_json='{}'")
        db.execute("CREATE TRIGGER unexpected_claim AFTER UPDATE ON generation_bindings BEGIN INSERT INTO memory_settings VALUES('unexpected','write'); END")
    with pytest.raises(NativeCatalogueMetadataError) as result:
        owner.claim_profile(root, "initial", "sqlite_vec_l3", PROFILE)
    assert result.value.receipt.stage is MetadataStage.WRITE
    assert result.value.receipt.extent is CatalogueExtent.NOT_APPLIED
    with store.connection(write=True) as db:
        assert db.execute("SELECT * FROM memory_settings").fetchall() == []
        assert db.execute("SELECT profile_json FROM generation_bindings").fetchone()[0] == "{}"
        db.execute("DROP TRIGGER unexpected_claim")
    with closing(sqlite3.connect(store.catalog_path)) as other:
        other.execute("BEGIN IMMEDIATE")
        with pytest.raises(NativeCatalogueMetadataError) as result:
            owner.claim_profile(root, "initial", "sqlite_vec_l3", PROFILE)
        assert result.value.receipt.stage is MetadataStage.BEGIN
    committed = owner.claim_profile(root, "initial", "sqlite_vec_l3", PROFILE)
    assert committed.extent is CatalogueExtent.COMMITTED and committed.profile == PROFILE
    conflict = owner.claim_profile(root, "initial", "sqlite_vec_l3", {"model_name": "ignored"})
    assert conflict.extent is CatalogueExtent.NOT_APPLIED and conflict.profile == PROFILE
    with pytest.raises(PermissionError):
        MemoryStorage(root, read_only=True, catalogue_initializer=owner).claim_generation_profile("initial", "sqlite_vec_l3", PROFILE)


def test_retains_metadata_callables(native_module, tmp_path, monkeypatch):
    owner = NativeMemoryCatalogueInitialization(native_module)
    MemoryStorage(tmp_path).create_initial()
    monkeypatch.setattr(native_module, "claim_memory_generation_profile", None)
    monkeypatch.setattr(native_module, "query_memory_catalogue", None)
    assert owner.committed_binding(tmp_path) == ("initial", "sqlite_vec_l3")
    assert owner.claim_profile(tmp_path, "initial", "sqlite_vec_l3", PROFILE).profile == PROFILE
    with pytest.raises(RuntimeError, match="native memory catalogue metadata contract unavailable"):
        NativeMemoryCatalogueInitialization(native_module)


@pytest.mark.parametrize("kind", ["head", "profile", "claim", "busy", "trigger", "malformed", "absent"])
def test_noexcept_metadata_driver(tmp_path, kind):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_memory_catalogue_metadata_driver" if build else None
    if driver is None or not driver.exists():
        pytest.skip("native catalogue metadata driver not built")
    store = MemoryStorage(tmp_path)
    store.create_initial()
    other = None
    if kind in ("trigger", "malformed"):
        with store.connection(write=True) as db:
            if kind == "trigger":
                db.execute("CREATE TRIGGER unexpected_claim AFTER UPDATE ON generation_bindings BEGIN INSERT INTO memory_settings VALUES('unexpected','write'); END")
            else:
                db.execute("UPDATE generation_bindings SET profile_json='bad'")
    elif kind == "busy":
        other = sqlite3.connect(store.catalog_path)
        other.execute("BEGIN IMMEDIATE")
    if kind in ("head", "profile", "malformed", "absent"):
        command = [str(driver), "query", str(tmp_path), "0" if kind == "head" else "5", "missing" if kind == "absent" else "initial"]
    else:
        command = [str(driver), "claim", str(tmp_path), "initial", "sqlite_vec_l3", json.dumps(PROFILE)]
    memcheck = os.environ.get("PAL_NATIVE_CATALOGUE_METADATA_MEMCHECK") == "1"
    if memcheck:
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", *command]
    try:
        result = subprocess.run(command, capture_output=True, text=True, timeout=30)
        assert result.returncode == (1 if kind in ("busy", "trigger", "malformed") else 0), result.stderr
        if memcheck:
            assert "ERROR SUMMARY: 0 errors" in result.stderr
        stage, system, sqlite, cleanup, extent, present, flag, size = map(int, result.stdout.split())
        assert not system and not cleanup
        if kind == "claim":
            assert (stage, sqlite, extent, present, flag, size) == (0, 0, 1, 1, 0, len(PROFILE))
        elif kind in ("busy", "trigger", "malformed"):
            assert stage and sqlite and not extent
        elif kind == "absent":
            assert not stage and not present and not extent
        else:
            assert not stage and present and not extent
    finally:
        if other:
            other.close()
