"""Native startup generation-fence recovery and portable behavior oracle."""
from __future__ import annotations

import asyncio
import fcntl
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from pal.memory.native_fence import FenceExtent, FenceStage, NativeMemoryFenceError, NativeMemoryFenceRecovery
from pal.memory.storage import MemoryStorage
from tests.test_native_live_bridge import native_module  # noqa: F401


def _fixture(root: Path, *, retired=False, marker=True, writable=0, guard=True):
    generation = root / "memory" / "generations" / "source"
    generation.mkdir(parents=True)
    catalog = root / "memory" / "archive.sqlite3"
    with sqlite3.connect(catalog) as db:
        db.executescript("""
            CREATE TABLE generations(generation_id TEXT PRIMARY KEY, retired_at TEXT, collected INTEGER NOT NULL);
            CREATE TABLE memory_head(singleton INTEGER PRIMARY KEY, generation_id TEXT);
            CREATE TABLE memory_settings(key TEXT PRIMARY KEY, value TEXT NOT NULL);
            INSERT INTO memory_settings VALUES('unrelated','preserved');
            INSERT INTO generations VALUES('source',NULL,0);
            INSERT INTO memory_head VALUES(1,'source');
        """)
        if retired:
            db.execute("UPDATE generations SET retired_at='fixture' WHERE generation_id='source'")
            db.execute("INSERT INTO generations VALUES('new',NULL,0)")
            db.execute("UPDATE memory_head SET generation_id='new'")
        if marker:
            db.execute("INSERT INTO memory_settings VALUES('frozen_generation','source')")
    database = generation / "memory.sqlite3"
    with sqlite3.connect(database) as db:
        db.execute("CREATE TABLE contents(value TEXT)")
        db.execute("INSERT INTO contents VALUES('preserved')")
        if guard:
            db.execute("CREATE TABLE memory_generation_guard(singleton INTEGER PRIMARY KEY, writable INTEGER NOT NULL)")
            db.execute("INSERT INTO memory_generation_guard VALUES(1,?)", (writable,))
    return catalog, database, generation


def _state(catalog, database):
    with sqlite3.connect(catalog) as db:
        settings = db.execute("SELECT * FROM memory_settings ORDER BY key").fetchall()
        head = db.execute("SELECT * FROM memory_head").fetchall()
        generations = db.execute("SELECT * FROM generations ORDER BY generation_id").fetchall()
    with sqlite3.connect(database) as db:
        guard = (db.execute("SELECT * FROM memory_generation_guard").fetchall()
                 if db.execute("SELECT 1 FROM sqlite_master WHERE name='memory_generation_guard'").fetchone() else None)
        content = db.execute("SELECT * FROM contents").fetchall()
    return settings, head, generations, guard, content


@pytest.mark.parametrize("retired,marker,writable,guard", [
    (False, True, 0, True), (False, False, 0, True), (False, True, 1, True),
    (True, True, 0, True), (False, True, 0, False), (False, False, 1, True),
])
def test_native_generation_fence_matches_portable(native_module, tmp_path, retired, marker, writable, guard):
    options = dict(retired=retired, marker=marker, writable=writable, guard=guard)
    native_root, portable_root = tmp_path / "native", tmp_path / "portable"
    catalog, database, _ = _fixture(native_root, **options)
    reference, reference_db, _ = _fixture(portable_root, **options)
    legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if legacy:
        assert subprocess.check_output(["git", "-C", legacy, "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
        code = "from pathlib import Path; from pal.memory.storage import MemoryStorage; import sys; MemoryStorage(Path(sys.argv[1])).recover_abandoned_fence()"
        subprocess.run([sys.executable, "-c", code, str(portable_root)], cwd=legacy,
                       env={**os.environ, "PYTHONPATH": str(Path(legacy) / "src")}, check=True, timeout=15)
    else:
        MemoryStorage(portable_root).recover_abandoned_fence()
    owner = NativeMemoryFenceRecovery(native_module)
    receipt = owner.recover(native_root)
    assert receipt.generation == "source"
    assert receipt.guard is (FenceExtent.COMMITTED if guard and not retired and writable == 0 else FenceExtent.NOT_APPLIED)
    assert receipt.catalogue is (FenceExtent.COMMITTED if marker else FenceExtent.NOT_APPLIED)
    assert _state(catalog, database) == _state(reference, reference_db)
    if not retired:
        again = owner.recover(native_root)
        assert again.guard is FenceExtent.NOT_APPLIED and again.catalogue is FenceExtent.NOT_APPLIED
        assert _state(catalog, database) == _state(reference, reference_db)


@pytest.mark.parametrize("case,stage", [
    ("writer", FenceStage.WRITER), ("catalogue_busy", FenceStage.CAPTURE),
    ("guard_busy", FenceStage.GUARD), ("guard_trigger", FenceStage.GUARD), ("guard_side_effect", FenceStage.GUARD),
    ("bad_guard", FenceStage.GUARD), ("bad_guard_schema", FenceStage.GUARD), ("missing_db", FenceStage.GUARD), ("symlink", FenceStage.GUARD),
])
def test_fence_recovery_refuses_without_clearing_marker(native_module, tmp_path, case, stage):
    catalog, database, generation = _fixture(tmp_path)
    other = None
    lock = None
    if case == "writer":
        lock = (generation / "writer.lock").open("a+b")
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    elif case == "catalogue_busy":
        other = sqlite3.connect(catalog)
        other.execute("BEGIN EXCLUSIVE")
    elif case == "guard_busy":
        other = sqlite3.connect(database)
        other.execute("BEGIN EXCLUSIVE")
    elif case == "guard_trigger":
        with sqlite3.connect(database) as db:
            db.execute("CREATE TRIGGER refuse_guard BEFORE UPDATE ON memory_generation_guard BEGIN SELECT RAISE(ABORT,'fixture'); END")
    elif case == "guard_side_effect":
        with sqlite3.connect(database) as db:
            db.execute("CREATE TRIGGER change_content AFTER UPDATE ON memory_generation_guard BEGIN UPDATE contents SET value='changed'; END")
    elif case == "bad_guard":
        with sqlite3.connect(database) as db:
            db.execute("UPDATE memory_generation_guard SET writable=4294967296")
    elif case == "bad_guard_schema":
        with sqlite3.connect(database) as db:
            db.execute("DROP TABLE memory_generation_guard")
            db.execute("CREATE VIEW memory_generation_guard AS SELECT 1 AS singleton,0 AS writable")
    elif case == "missing_db":
        database.unlink()
    elif case == "symlink":
        renamed = database.with_name("other.sqlite3")
        database.rename(renamed)
        database.symlink_to(renamed)
    try:
        with pytest.raises(NativeMemoryFenceError) as failure:
            NativeMemoryFenceRecovery(native_module).recover(tmp_path)
        receipt = failure.value.receipt
        assert receipt.stage is stage
        assert receipt.guard is FenceExtent.NOT_APPLIED and receipt.catalogue is FenceExtent.NOT_APPLIED
    finally:
        if other:
            other.close()
        if lock:
            lock.close()
    with sqlite3.connect(catalog) as db:
        assert db.execute("SELECT value FROM memory_settings WHERE key='frozen_generation'").fetchone() == ("source",)
    if case == "missing_db":
        assert not database.exists()
    else:
        with sqlite3.connect(database) as db:
            assert db.execute("SELECT writable FROM memory_generation_guard").fetchone() == ((4294967296 if case == "bad_guard" else 0),)
            assert db.execute("SELECT * FROM contents").fetchall() == [("preserved",)]


@pytest.mark.parametrize("side_effect", [False, True])
def test_catalogue_clear_failure_preserves_explicit_partial_extent_and_retries(native_module, tmp_path, side_effect):
    catalog, database, _ = _fixture(tmp_path)
    with sqlite3.connect(catalog) as db:
        if side_effect:
            db.execute("CREATE TRIGGER refuse_clear AFTER DELETE ON memory_settings WHEN OLD.key='frozen_generation' BEGIN UPDATE memory_settings SET value='changed' WHERE key='unrelated'; END")
        else:
            db.execute("CREATE TRIGGER refuse_clear BEFORE DELETE ON memory_settings WHEN OLD.key='frozen_generation' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    owner = NativeMemoryFenceRecovery(native_module)
    with pytest.raises(NativeMemoryFenceError) as failure:
        owner.recover(tmp_path)
    receipt = failure.value.receipt
    assert receipt.stage is FenceStage.CLEAR
    assert receipt.guard is FenceExtent.COMMITTED and receipt.catalogue is FenceExtent.NOT_APPLIED
    with sqlite3.connect(catalog) as db:
        assert db.execute("SELECT value FROM memory_settings WHERE key='frozen_generation'").fetchone() == ("source",)
        assert db.execute("SELECT value FROM memory_settings WHERE key='unrelated'").fetchone() == ("preserved",)
        db.execute("DROP TRIGGER refuse_clear")
    assert _state(catalog, database)[3] == [(1, 1)]
    retried = owner.recover(tmp_path)
    assert retried.guard is FenceExtent.NOT_APPLIED and retried.catalogue is FenceExtent.COMMITTED
    assert _state(catalog, database)[0] == [("unrelated", "preserved")]


def test_missing_runtime_fence_recovery_does_not_create_storage(native_module, tmp_path):
    root = tmp_path / "missing"
    with pytest.raises(NativeMemoryFenceError) as failure:
        NativeMemoryFenceRecovery(native_module).recover(root)
    assert failure.value.receipt.stage is FenceStage.ROOT
    assert not root.exists()


def test_native_fence_factory_retains_admitted_callable(native_module, tmp_path, monkeypatch):
    _fixture(tmp_path)
    owner = NativeMemoryFenceRecovery(native_module)
    monkeypatch.setattr(native_module, "recover_memory_fence", None)
    monkeypatch.setattr(native_module, "MEMORY_FENCE_RECOVERY_ENABLED", 0)
    assert owner.recover(tmp_path).stage is FenceStage.COMPLETE
    with pytest.raises(RuntimeError, match="memory fence recovery contract unavailable"):
        NativeMemoryFenceRecovery(native_module)


def test_actual_native_startup_uses_native_fence_not_portable_recovery(native_module, tmp_path, monkeypatch):
    from tests.legacy_host.native_profile import _PILOTS
    from tests.legacy_host.service import compose_runtime
    from pal.wizard import WizardService

    for variable in _PILOTS.values():
        monkeypatch.delenv(variable, raising=False)
    root = tmp_path / "runtime"
    wizard = WizardService()
    provisioned = wizard.provision_stub_runtime(root)
    storage = MemoryStorage(root)
    generation = storage.create_initial()
    storage.set_frozen(generation, True)
    with sqlite3.connect(storage.path(generation)) as db:
        db.execute("UPDATE memory_generation_guard SET writable=0")

    def forbidden(*args, **kwargs):
        pytest.fail("native startup used Python fence recovery")

    monkeypatch.setattr(MemoryStorage, "recover_abandoned_fence", forbidden)

    async def run():
        handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                                 database=provisioned.database, native_core=True)
        try:
            assert not storage.is_frozen(generation)
            with sqlite3.connect(storage.path(generation)) as db:
                assert db.execute("SELECT writable FROM memory_generation_guard").fetchone() == (1,)
        finally:
            await handle.stop_async()

    asyncio.run(run())


@pytest.mark.parametrize("case", ["active", "retired", "partial", "locked", "guard_schema", "guard_side_effect", "catalogue_side_effect"])
def test_exception_disabled_fence_driver(tmp_path, case):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("native model build not supplied")
    driver = Path(build) / "native_memory_fence_driver"
    if not driver.is_file():
        pytest.skip("native memory fence driver not built")
    catalog, database, generation = _fixture(tmp_path, retired=case == "retired")
    lock = None
    if case == "partial":
        with sqlite3.connect(catalog) as db:
            db.execute("CREATE TRIGGER refuse_clear BEFORE DELETE ON memory_settings WHEN OLD.key='frozen_generation' BEGIN SELECT RAISE(ABORT,'fixture'); END")
    if case == "guard_schema":
        with sqlite3.connect(database) as db:
            db.execute("DROP TABLE memory_generation_guard")
            db.execute("CREATE VIEW memory_generation_guard AS SELECT 1 AS singleton,0 AS writable")
    if case == "guard_side_effect":
        with sqlite3.connect(database) as db:
            db.execute("CREATE TRIGGER change_content AFTER UPDATE ON memory_generation_guard BEGIN UPDATE contents SET value='changed'; END")
    if case == "catalogue_side_effect":
        with sqlite3.connect(catalog) as db:
            db.execute("CREATE TRIGGER change_other AFTER DELETE ON memory_settings WHEN OLD.key='frozen_generation' BEGIN UPDATE memory_settings SET value='changed' WHERE key='unrelated'; END")
    if case == "locked":
        lock = (generation / "writer.lock").open("a+b")
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    command = [str(driver), str(tmp_path)]
    if os.environ.get("PAL_NATIVE_FENCE_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", *command]
    try:
        result = subprocess.run(command, capture_output=True, text=True, timeout=30)
        assert result.returncode == (0 if case in {"active", "retired"} else 1), result.stderr
        if os.environ.get("PAL_NATIVE_FENCE_MEMCHECK") == "1":
            print(result.stderr)
            assert "ERROR SUMMARY: 0 errors" in result.stderr
        stage, _, _, cleanup, guard, archive, name = result.stdout.split()
        assert int(cleanup) == 0 and name == "source"
        expected = {"active": (0, 1, 1), "retired": (0, 0, 1), "partial": (9, 1, 0), "locked": (5, 0, 0),
                    "guard_schema": (7, 0, 0), "guard_side_effect": (7, 0, 0), "catalogue_side_effect": (9, 1, 0)}
        assert (int(stage), int(guard), int(archive)) == expected[case]
        if case == "guard_schema":
            with sqlite3.connect(database) as db:
                assert db.execute("SELECT writable FROM memory_generation_guard").fetchone() == (0,)
        else:
            assert _state(catalog, database)[3] == [(1, int(case in {"active", "partial", "catalogue_side_effect"}))]
        assert _state(catalog, database)[0][-1] == ("unrelated", "preserved")
        assert _state(catalog, database)[4] == [("preserved",)]
    finally:
        if lock:
            lock.close()
