"""Native catalogue transaction and independent portable schema/head oracle."""
from __future__ import annotations

import asyncio
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from pal.memory.native_catalogue import CatalogueExtent, CatalogueStage, NativeMemoryCatalogueError, NativeMemoryCatalogueInitialization
from pal.memory.storage import MemoryStorage
from tests.test_native_live_bridge import native_module  # noqa: F401


def _schema(path):
    with sqlite3.connect(path) as db:
        return db.execute("SELECT type,name,sql FROM sqlite_master WHERE name NOT LIKE 'sqlite_%' ORDER BY type,name").fetchall()


def _catalogue(root):
    return root / "memory" / "archive.sqlite3"


def _publish(path, *, generation="fixture", retired=None, collected=0, published="fixture"):
    with sqlite3.connect(path) as db:
        db.execute("INSERT INTO generations VALUES(?,?,?,?,?)", (generation, "fixture", published, retired, collected))
        db.execute("INSERT INTO memory_head VALUES(1,?)", (generation,))


def _portable_initialize(root):
    legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not legacy:
        MemoryStorage(root).initialize()
        return
    assert subprocess.check_output(["git", "-C", legacy, "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    code = "from pathlib import Path; from pal.memory.storage import MemoryStorage; import sys; MemoryStorage(Path(sys.argv[1])).initialize()"
    subprocess.run([sys.executable, "-c", code, str(root)], cwd=legacy,
                   env={**os.environ, "PYTHONPATH": str(Path(legacy) / "src")}, check=True, timeout=15)


def test_native_catalogue_matches_independent_legacy(native_module, tmp_path):
    native, legacy = tmp_path / "native", tmp_path / "legacy"
    native.mkdir()
    legacy.mkdir()
    owner = NativeMemoryCatalogueInitialization(native_module)
    initial = owner.initialize(native)
    assert initial.head is None and initial.wal and initial.extent is CatalogueExtent.COMMITTED
    _portable_initialize(legacy)
    assert _schema(_catalogue(native)) == _schema(_catalogue(legacy))
    for root in (native, legacy):
        path = _catalogue(root)
        _publish(path)
        with sqlite3.connect(path) as db:
            db.execute("INSERT INTO generations VALUES('old','fixture','fixture','retired',0)")
            db.execute("INSERT INTO memory_settings VALUES('unrelated','preserved')")
    _portable_initialize(legacy)
    for _ in range(2):
        receipt = owner.initialize(native)
        assert receipt.head == "fixture" and receipt.extent is CatalogueExtent.COMMITTED
    for root in (native, legacy):
        with sqlite3.connect(_catalogue(root)) as db:
            assert db.execute("SELECT * FROM generation_bindings ORDER BY generation_id").fetchall() == [
                ("fixture", "sqlite_vec_l3", "{}"), ("old", "sqlite_vec_l3", "{}")]
            assert db.execute("SELECT * FROM memory_settings").fetchall() == [("unrelated", "preserved")]


@pytest.mark.parametrize("kind", ["missing_generation", "retired", "collected", "unpublished", "invalid_id", "orphan_fence"])
def test_invalid_head_refuses_without_publishing_binding(native_module, tmp_path, kind):
    owner = NativeMemoryCatalogueInitialization(native_module)
    owner.initialize(tmp_path)
    path = _catalogue(tmp_path)
    if kind in {"missing_generation", "orphan_fence"}:
        with sqlite3.connect(path) as db:
            if kind == "missing_generation":
                db.execute("INSERT INTO memory_head VALUES(1,'missing')")
            else:
                db.execute("INSERT INTO memory_settings VALUES('frozen_generation','missing')")
    else:
        _publish(path, generation="invalid/path" if kind == "invalid_id" else "fixture",
                 retired="retired" if kind == "retired" else None,
                 collected=int(kind == "collected"), published=None if kind == "unpublished" else "fixture")
    before = path.read_bytes()
    with pytest.raises(NativeMemoryCatalogueError) as failure:
        owner.initialize(tmp_path)
    assert failure.value.receipt.stage is CatalogueStage.HEAD
    assert failure.value.receipt.extent is CatalogueExtent.NOT_APPLIED
    assert path.read_bytes() == before
    with sqlite3.connect(path) as db:
        assert not db.execute("SELECT * FROM generation_bindings").fetchall()


@pytest.mark.parametrize("kind", ["wrong_columns", "wrong_fts", "view"])
def test_schema_failure_rolls_back_ddl(native_module, tmp_path, kind):
    path = _catalogue(tmp_path)
    path.parent.mkdir()
    with sqlite3.connect(path) as db:
        if kind == "wrong_columns":
            db.execute("CREATE TABLE memory_head(singleton INTEGER)")
        elif kind == "wrong_fts":
            db.execute("CREATE TABLE archive_fts(document_id,body)")
        else:
            db.execute("CREATE VIEW memory_settings AS SELECT 'key' AS key,'value' AS value")
    before = _schema(path)
    with pytest.raises(NativeMemoryCatalogueError) as failure:
        NativeMemoryCatalogueInitialization(native_module).initialize(tmp_path)
    assert failure.value.receipt.stage is CatalogueStage.SCHEMA
    assert failure.value.receipt.extent is CatalogueExtent.NOT_APPLIED
    assert _schema(path) == before


def test_backfill_side_effects_roll_back(native_module, tmp_path):
    owner = NativeMemoryCatalogueInitialization(native_module)
    owner.initialize(tmp_path)
    path = _catalogue(tmp_path)
    _publish(path)
    with sqlite3.connect(path) as db:
        db.execute("INSERT INTO memory_settings VALUES('unrelated','preserved')")
        db.execute("CREATE TRIGGER change_other AFTER INSERT ON generation_bindings BEGIN UPDATE memory_settings SET value='changed'; END")
    with pytest.raises(NativeMemoryCatalogueError) as failure:
        owner.initialize(tmp_path)
    assert failure.value.receipt.stage is CatalogueStage.SCHEMA
    assert failure.value.receipt.extent is CatalogueExtent.NOT_APPLIED
    with sqlite3.connect(path) as db:
        assert db.execute("SELECT * FROM memory_settings").fetchall() == [("unrelated", "preserved")]
        assert db.execute("SELECT * FROM generation_bindings").fetchall() == []
        db.execute("DROP TRIGGER change_other")
    assert owner.initialize(tmp_path).head == "fixture"


def test_initialization_does_not_wait_for_database_owner(native_module, tmp_path):
    owner = NativeMemoryCatalogueInitialization(native_module)
    owner.initialize(tmp_path)
    path = _catalogue(tmp_path)
    with sqlite3.connect(path) as db:
        db.execute("BEGIN IMMEDIATE")
        with pytest.raises(NativeMemoryCatalogueError) as failure:
            owner.initialize(tmp_path)
        assert failure.value.receipt.stage in {CatalogueStage.JOURNAL, CatalogueStage.TRANSACTION}
        assert failure.value.receipt.extent is CatalogueExtent.NOT_APPLIED


def test_native_catalogue_retains_admitted_callable(native_module, tmp_path, monkeypatch):
    owner = NativeMemoryCatalogueInitialization(native_module)
    monkeypatch.setattr(native_module, "initialize_memory_catalogue", None)
    monkeypatch.setattr(native_module, "MEMORY_CATALOGUE_INIT_ENABLED", 0)
    assert owner.initialize(tmp_path).head is None
    with pytest.raises(RuntimeError, match="native memory catalogue initialization contract unavailable"):
        NativeMemoryCatalogueInitialization(native_module)


def test_actual_native_startup_does_not_execute_portable_catalogue_sql(native_module, tmp_path, monkeypatch):
    from tests.legacy_host.service import compose_runtime
    from tests.legacy_host.native_profile import _PILOTS
    from pal.memory import storage
    from pal.wizard import WizardService

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)
    root = tmp_path / "runtime"
    wizard = WizardService()
    provisioned = wizard.provision_stub_runtime(root)
    monkeypatch.setattr(storage, "CATALOG_SCHEMA", "unconditionally invalid SQL")

    async def run():
        handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                                 database=provisioned.database, native_core=True)
        try:
            assert MemoryStorage(root).current() == "migrated"
        finally:
            await handle.stop_async()

    asyncio.run(run())


@pytest.mark.parametrize("kind", ["fresh", "head", "invalid", "schema", "busy"])
def test_exception_disabled_catalogue_driver(tmp_path, kind):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("native model build not supplied")
    driver = Path(build) / "native_memory_catalogue_driver"
    if not driver.is_file():
        pytest.skip("native memory catalogue driver not built")
    path = _catalogue(tmp_path)
    other = None
    if kind == "schema":
        path.parent.mkdir()
        with sqlite3.connect(path) as db:
            db.execute("CREATE TABLE memory_head(singleton INTEGER)")
    elif kind != "fresh":
        MemoryStorage(tmp_path).initialize()
        if kind == "head":
            _publish(path)
        elif kind == "invalid":
            _publish(path, retired="retired")
        else:
            other = sqlite3.connect(path)
            other.execute("BEGIN IMMEDIATE")
    command = [str(driver), str(tmp_path)]
    if os.environ.get("PAL_NATIVE_CATALOGUE_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", *command]
    try:
        result = subprocess.run(command, capture_output=True, text=True, timeout=30)
        assert result.returncode == (0 if kind in {"fresh", "head"} else 1), result.stderr
        if os.environ.get("PAL_NATIVE_CATALOGUE_MEMCHECK") == "1":
            print(result.stderr)
            assert "ERROR SUMMARY: 0 errors" in result.stderr
        stage, _, _, cleanup, extent, wal, head = result.stdout.split()
        assert int(cleanup) == 0
        if kind in {"fresh","head"}:
            assert (int(stage), int(extent), int(wal), head) == (0,1,1,"fixture" if kind == "head" else "-")
        else:
            assert int(extent) == 0 and head == "-"
            assert int(stage) in ({"invalid": (7,), "schema": (6,), "busy": (4,5)}[kind])
    finally:
        if other:
            other.close()
