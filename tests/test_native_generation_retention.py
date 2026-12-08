"""Native local generation pins, read handles and retention against portable storage."""
from __future__ import annotations

from contextlib import closing
from datetime import datetime, timezone, timedelta
import fcntl
import os
from pathlib import Path
import sqlite3
import subprocess

import pytest

from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
from pal.memory.native_generation_retention import Extent, NativeGenerationRetentionError, Stage
from pal.memory.storage import MemoryStorage
from tests.test_native_live_bridge import native_module  # noqa: F401


NOW = datetime(2026, 1, 10, tzinfo=timezone.utc)
OLD = (NOW - timedelta(days=8)).isoformat()


def _storage(root, module):
    storage = MemoryStorage(root, catalogue_initializer=NativeMemoryCatalogueInitialization(module) if module else None)
    storage.create_initial()
    return storage


def _generation(storage, name, *, published=None, retired=None, created=OLD, directory=True):
    with storage.connection(write=True) as db:
        db.execute("INSERT OR IGNORE INTO generations VALUES(?,?,NULL,NULL,0)", (name, created))
    if directory:
        with closing(storage.open(name)) as repo:
            storage.seal(repo)
    with storage.connection(write=True) as db:
        db.execute("UPDATE generations SET created_at=?,published_at=?,retired_at=? WHERE generation_id=?",
                   (created, published, retired, name))


def _publish_head(storage, name):
    with storage.connection(write=True) as db:
        db.execute("UPDATE generations SET retired_at=? WHERE generation_id=(SELECT generation_id FROM memory_head)", (OLD,))
        db.execute("UPDATE generations SET published_at=COALESCE(published_at,?),retired_at=NULL WHERE generation_id=?", (NOW.isoformat(), name))
        db.execute("INSERT INTO generation_bindings VALUES(?,?,?)", (name, "sqlite_vec_l3", "{}"))
        db.execute("UPDATE memory_head SET generation_id=?", (name,))


def _snapshot(storage):
    with storage.connection() as db:
        return [tuple(r) for r in db.execute("SELECT generation_id,collected FROM generations ORDER BY generation_id")]


@pytest.mark.parametrize("native", [False, True])
def test_pin_and_release_contract(native_module, tmp_path, monkeypatch, native):
    storage = _storage(tmp_path, native_module if native else None)
    _generation(storage, "next")
    with monkeypatch.context() as p:
        if native:
            p.setattr(storage, "connection", lambda **kw: pytest.fail("native pin called portable SQL"))
        assert storage.pin("active", managed=True) == "initial"
        assert storage.pin("active") == "initial"
        storage.release("absent")
        with pytest.raises(RuntimeError, match="no live memory generation pin"):
            storage.pinned("absent")
        with pytest.raises(ValueError):
            storage.pin("")
    _publish_head(storage, "next")
    with storage.connection() as db:
        assert db.execute("SELECT workflow_id FROM workflow_memory_owners").fetchall()[0][0] == "active"
    assert storage.pin("active") == storage.pinned("active") == "initial"
    assert storage.pin("absent") == "next"
    storage.release("active")
    storage.release("active")
    with pytest.raises(RuntimeError, match="cannot reacquire"):
        storage.pin("active", managed=True)
    with pytest.raises(RuntimeError, match="no live memory generation pin"):
        storage.pinned("active")
    readonly = MemoryStorage(tmp_path, read_only=True, catalogue_initializer=storage.catalogue_initializer)
    assert readonly.pinned("absent") == "next"
    for op in (lambda: readonly.pin("other"), lambda: readonly.release("absent"), lambda: readonly.collect(now=NOW)):
        with pytest.raises(PermissionError):
            op()


def test_native_retention_matches_portable(native_module, tmp_path):
    snapshots = []
    for root, module in [(tmp_path / "portable", None), (tmp_path / "native", native_module)]:
        storage = _storage(root, module)
        storage.pin("keep")
        with storage.connection(write=True) as db:
            db.execute("UPDATE generations SET published_at=? WHERE generation_id='initial'", (OLD,))
        for i in range(3):
            _generation(storage, f"published{i}", published=f"2026-01-0{i+3}T00:00:00+00:00", retired=OLD)
        _publish_head(storage, "published2")
        _generation(storage, "expired")
        _generation(storage, "absent", directory=False)
        _generation(storage, "fresh", created=NOW.isoformat())
        _generation(storage, "reader")
        _generation(storage, "exact", created=(NOW - timedelta(days=7)).isoformat())
        _generation(storage, "micro_later", created=(NOW - timedelta(days=7) + timedelta(microseconds=1)).isoformat())
        with (storage.path("reader").parent / "readers.lock").open("rb") as reader:
            fcntl.flock(reader, fcntl.LOCK_SH)
            removed = storage.collect(now=NOW)
            assert set(removed) == {"published0", "expired", "absent", "exact"}
            assert storage.path("reader").exists()
        assert storage.collect(now=NOW) == ["reader"]
        assert storage.path("initial").exists()
        storage.release("keep")
        assert storage.collect(now=NOW) == ["initial"]
        snapshots.append((_snapshot(storage), sorted(p.name for p in (storage.root / "generations").iterdir())))
    assert snapshots[0] == snapshots[1]


def test_native_reader_handles_and_pin_release(native_module, tmp_path, monkeypatch):
    storage = _storage(tmp_path, native_module)
    storage.pin("reader")
    _generation(storage, "next", published=NOW.isoformat())
    _generation(storage, "prior", published=(NOW - timedelta(days=1)).isoformat())
    with storage.connection(write=True) as db:
        db.execute("UPDATE generations SET published_at=? WHERE generation_id='initial'", (OLD,))
    _publish_head(storage, "next")
    locations = [storage.catalog_path, storage.path("initial")]
    sidecars = [Path(str(path) + suffix) for path in locations for suffix in ("-wal", "-shm")]
    assert not any(p.exists() for p in sidecars)
    with monkeypatch.context() as p:
        p.setattr(storage, "connection", lambda **kw: pytest.fail("native read lease called portable SQL"))
        with storage.worker_read_lease("reader"):
            assert all(path.is_file() for path in sidecars)
            assert not Path(str(storage.path("next"))+"-shm").exists()
            readonly = MemoryStorage(tmp_path, read_only=True)
            assert readonly.current() == "next"
            assert readonly.pinned("reader") == "initial"
            storage.release("reader")
            with pytest.raises(RuntimeError, match="no live memory generation pin"):
                readonly.pinned("reader")
            assert storage.collect(now=NOW) == []
            assert storage.path("initial").exists()
    assert not any(p.exists() for p in sidecars)
    assert storage.collect(now=NOW) == ["initial"]


def test_collection_receipt_preserves_physical_extent(native_module, tmp_path):
    storage = _storage(tmp_path, native_module)
    _generation(storage, "expired")
    # An entry inside a generation is not authority to traverse another directory.
    outside = tmp_path / "fixture-sentinel"
    outside.mkdir()
    (outside / "data").write_text("untouched")
    (storage.path("expired").parent / "link").symlink_to(outside, target_is_directory=True)
    with storage.connection(write=True) as db:
        db.execute("CREATE TRIGGER refuse_collect BEFORE UPDATE OF collected ON generations WHEN NEW.collected=1 BEGIN SELECT RAISE(ABORT,'fixture'); END")
    with pytest.raises(NativeGenerationRetentionError) as failure:
        storage.collect(now=NOW)
    receipt = failure.value.receipt
    assert receipt.stage is Stage.WRITE and receipt.extent is Extent.NOT_APPLIED
    assert receipt.removed == ("expired",) and receipt.collected == ()
    assert not storage.path("expired").parent.exists()
    assert (outside / "data").read_text() == "untouched"
    with storage.connection(write=True) as db:
        assert db.execute("SELECT collected FROM generations WHERE generation_id='expired'").fetchone()[0] == 0
        db.execute("DROP TRIGGER refuse_collect")
    assert storage.collect(now=NOW) == ["expired"]


def test_native_timestamp_exactness():
    directory = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not directory:
        pytest.skip("no standalone native build selected")
    driver = Path(directory) / "native_generation_retention_driver"
    if not driver.is_file():
        pytest.skip("native generation retention driver not built")
    epoch = datetime(1970, 1, 1, tzinfo=timezone.utc)
    for stamp in ("1969-12-31T23:59:59.999999Z", "2024-02-29T02:00:01.123456+05:30",
                  "2000-01-01T00:00:00.000001-01:02:03.456789", "2026-01-01T00:00:00+00:00"):
        diff = datetime.fromisoformat(stamp) - epoch
        expected = (diff.days*86400 + diff.seconds)*1000000 + diff.microseconds
        assert int(subprocess.check_output([driver, "timestamp", stamp])) == expected
    for stamp in ("2026-02-29T00:00:00+00:00", "2024-01-01T00:00:00", "2024-01-01T00:00:60Z"):
        assert subprocess.run([driver, "timestamp", stamp], check=False).returncode == 1


def test_collection_preserves_job_marker_and_writer(native_module, tmp_path):
    storage = _storage(tmp_path, native_module)
    for identity in ("job_source", "job_candidate", "frozen", "writer", "ordinary"):
        _generation(storage, identity)
    with storage.connection(write=True) as db:
        db.execute("CREATE TABLE memory_swap_jobs (job_id TEXT PRIMARY KEY,phase TEXT NOT NULL,source_generation TEXT NOT NULL,candidate_generation TEXT NOT NULL,state_json TEXT NOT NULL,updated_at TEXT NOT NULL)")
        db.execute("INSERT INTO memory_swap_jobs VALUES ('fixture','copying','job_source','job_candidate','{}',?)", (OLD,))
        db.execute("INSERT INTO memory_settings VALUES ('frozen_generation','frozen')")
    with (storage.path("writer").parent / "writer.lock").open("a+b") as writer:
        fcntl.flock(writer, fcntl.LOCK_EX)
        assert storage.collect(now=NOW) == ["ordinary"]
    assert storage.collect(now=NOW) == ["writer"]
    with storage.connection(write=True) as db:
        db.execute("UPDATE memory_swap_jobs SET phase='complete'")
        db.execute("DELETE FROM memory_settings WHERE key='frozen_generation'")
    assert set(storage.collect(now=NOW)) == {"job_source", "job_candidate", "frozen"}


def test_pin_rollback_and_busy_lease(native_module, tmp_path):
    storage = _storage(tmp_path, native_module)
    with storage.connection(write=True) as db:
        db.execute("CREATE TRIGGER refuse_pin BEFORE INSERT ON workflow_pins BEGIN SELECT RAISE(ABORT,'fixture'); END")
    with pytest.raises(NativeGenerationRetentionError) as failure:
        storage.pin("refused", managed=True)
    assert failure.value.receipt.stage is Stage.WRITE
    assert failure.value.receipt.extent is Extent.NOT_APPLIED
    with storage.connection(write=True) as db:
        assert db.execute("SELECT count(*) FROM workflow_memory_owners").fetchone()[0] == 0
        assert db.execute("SELECT count(*) FROM workflow_pins").fetchone()[0] == 0
        db.execute("DROP TRIGGER refuse_pin")
    storage.pin("held")
    with (storage.path("initial").parent / "readers.lock").open("rb") as reader:
        fcntl.flock(reader, fcntl.LOCK_EX)
        with pytest.raises(NativeGenerationRetentionError) as failure:
            with storage.worker_read_lease("held"):
                pytest.fail("lease admitted while exclusively held")
        assert failure.value.receipt.stage is Stage.LEASE
    with storage.worker_read_lease("held"):
        pass


def test_retention_cutoff_uses_elapsed_utc_days(native_module, tmp_path):
    from zoneinfo import ZoneInfo

    # The original timestamps have fixed offsets. The caller's timezone
    # crosses a daylight-saving transition during the retention interval.
    now = datetime(2026, 3, 10, 12, tzinfo=ZoneInfo("America/New_York"))
    cutoff = now.astimezone(timezone.utc) - timedelta(days=7)
    storage = _storage(tmp_path, native_module)
    _generation(storage, "exact", created=cutoff.isoformat())
    _generation(storage, "later", created=(cutoff+timedelta(microseconds=1)).isoformat())
    assert storage.collect(now=now) == ["exact"]


def test_native_read_token_reuses_only_after_cleanup(native_module, tmp_path):
    storage = _storage(tmp_path, native_module)
    storage.pin("live")
    owner = native_module.GenerationReadLease(1)
    failed = owner.acquire(str(tmp_path / "missing"), "live")
    assert failed[0] == Stage.OPEN
    assert failed[1] != 0
    ok = owner.acquire(str(tmp_path), "live")
    assert ok == (Stage.COMPLETE, 0, 0, 0, Extent.NOT_APPLIED, "initial")
    busy = owner.acquire(str(tmp_path), "live")
    assert busy[0] == Stage.INPUT
    assert owner.release() == ok
    assert owner.release()[0] == Stage.INPUT
    assert owner.acquire(str(tmp_path), "live") == ok
    assert owner.release() == ok
