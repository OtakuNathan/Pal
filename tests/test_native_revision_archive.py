"""Actual native catalogue archive against independent portable behavior."""
from __future__ import annotations

from contextlib import closing
import json

import pytest

from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
from pal.memory.native_revision_archive import Extent, NativeRevisionArchiveError, Operation, Stage
from pal.memory.storage import MemoryStorage
from tests.test_native_live_bridge import native_module  # noqa: F401


def _storage(root, module):
    storage = MemoryStorage(root, catalogue_initializer=NativeMemoryCatalogueInitialization(module) if module else None)
    storage.create_initial()
    return storage


def _revision(repo, identity, successors=(), *, title="Explicit interfaces", archived=0):
    document = {"document_id": identity, "title": title, "summary": "便捷检索 中文",
                "original_index": {"raw": "private"}, "extra": {"big": 2**100}}
    repo.database.execute_sql("INSERT INTO memory_revisions VALUES(?,?,?,?,?,?)",
                              (identity, 1, json.dumps(document, ensure_ascii=False),
                               json.dumps(successors), "corrected", archived))


def _table(storage, name):
    with storage.connection() as db:
        return [tuple(row) for row in db.execute(f"SELECT * FROM {name}")]


def _seed(storage, repo):
    _revision(repo, "old", ("next", "sibling"))
    _revision(repo, "unrelated", title="Unrelated text")
    storage.flush_revisions(repo)
    _revision(repo, "next", ("last",))
    _revision(repo, "pending", title="Explicit only pending")
    _revision(repo, "sibling", ("other",), archived=1)
    with storage.connection(write=True) as db:
        db.execute("INSERT INTO dreaming_batches VALUES('affected','[\"old\"]','{}', 'fixture','fixture')")
        db.execute("INSERT INTO dreaming_batches VALUES('unaffected','[\"unrelated\"]','{}', 'fixture','fixture')")
        db.execute("INSERT INTO dreaming_neighbors VALUES('old','f','{}')")
        db.execute("INSERT INTO dreaming_pairs VALUES('old','last','scope','f')")
        db.execute("INSERT INTO dreaming_runs VALUES('run',NULL,'completed','initial','{}',?,'fixture','fixture')",
                   (json.dumps({"input_records": 2, "usage": {"big": 2**100}, "notes": ["private"]}),))


def test_archive_and_tombstone_oracle(native_module, tmp_path, monkeypatch):
    snapshots = []
    for root, module in [(tmp_path/"portable", None), (tmp_path/"native", native_module)]:
        storage = _storage(root, module)
        with closing(storage.open()) as repo:
            _seed(storage, repo)
            with monkeypatch.context() as p:
                if module:
                    p.setattr(storage, "connection", lambda **kw: pytest.fail("native archive called portable SQL"))
                    original = repo.database.execute_sql
                    def forbid_revisions(sql, *args, **kwargs):
                        if "memory_revisions" in sql:
                            pytest.fail("native archive read portable revision rows")
                        return original(sql, *args, **kwargs)
                    p.setattr(repo.database, "execute_sql", forbid_revisions)
                observed = [storage.history("next", repo=repo),
                            storage.history("next"),
                            storage.search_archive("Explicit", repo=repo),
                            storage.search_archive("中文", repo=repo, limit=3),
                            storage.search_archive("Explicit", repo=repo, limit=0),
                            storage.search_archive("Explicit", repo=repo, limit=-1)]
                assert observed[0][0]["document"]["extra"]["big"] == 2**100
                assert "original_index" not in observed[0][0]["document"]
                assert "pending" in {item["document"]["document_id"] for item in observed[2]}
                storage.flush_revisions(repo)
                storage.flush_revisions(repo)
                refs = storage.forget(repo, "last")
                assert refs == {"old", "next", "sibling", "last", "other"}
                assert storage.deleted_refs() == refs
                assert all(storage.is_deleted(ref) for ref in refs)
                assert not storage.is_deleted("unrelated")
                assert storage.history("next", repo=repo) == []
                assert {item["document"]["document_id"] for item in storage.search_archive("Explicit", repo=repo)} == {"pending"}
                storage.flush_revisions(repo)
            records = [row[:5] for row in _table(storage, "archive_records")]
            batches = _table(storage, "dreaming_batches")
            run = json.loads(_table(storage, "dreaming_runs")[0][5])
            assert run == {"input_records": 2, "usage": {"big": 2**100}, "details_removed_after_forgetting": True}
            assert not _table(storage, "dreaming_neighbors") and not _table(storage, "dreaming_pairs")
            snapshots.append((observed, records, _table(storage, "archive_fts"), batches, run))
    assert snapshots[0] == snapshots[1]


def test_archive_stale_tokenization_and_rollback(native_module, tmp_path):
    storage = _storage(tmp_path, native_module)
    archive = storage.catalogue_initializer.archive
    with closing(storage.open()) as repo:
        _revision(repo, "old", ("next",))
        prepared = archive.tokenized_revisions(tmp_path, "initial")
        repo.database.execute_sql("UPDATE memory_revisions SET revision=2 WHERE document_id='old'")
        with pytest.raises(NativeRevisionArchiveError) as failure:
            archive.perform(tmp_path, Operation.FLUSH, "initial", prepared)
        assert failure.value.receipt.stage is Stage.STALE
        assert failure.value.receipt.extent is Extent.NOT_APPLIED
        assert not _table(storage, "archive_records")
        storage.flush_revisions(repo)
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER refuse_forget BEFORE DELETE ON archive_records BEGIN SELECT RAISE(ABORT,'fixture'); END")
        with pytest.raises(NativeRevisionArchiveError) as failure:
            storage.forget(repo, "next")
        assert failure.value.receipt.stage is Stage.WRITE
        assert failure.value.receipt.extent is Extent.NOT_APPLIED
        assert storage.deleted_refs() == set()
        assert len(_table(storage, "archive_records")) == len(_table(storage, "archive_fts")) == 1
        with storage.connection(write=True) as db:
            db.execute("DROP TRIGGER refuse_forget")
        assert storage.forget(repo, "next") == {"old", "next"}
        assert not _table(storage, "archive_records") and not _table(storage, "archive_fts")


def test_external_tombstone_and_readonly(native_module, tmp_path):
    destination = _storage(tmp_path/"destination", native_module)
    source = _storage(tmp_path/"source", native_module)
    with closing(destination.open()) as target_repo, closing(source.open()) as source_repo:
        _revision(target_repo, "old", ("next",))
        source.forget(source_repo, "old")
        destination.deletion_source = source
        assert destination.deleted_refs() == {"old"}
        assert destination.is_deleted("old")
        assert destination.history("next", repo=target_repo) == []
        assert destination.search_archive("Explicit", repo=target_repo) == []
        destination.inherit_deletions(source)
        destination.deletion_source = None
        assert destination.deleted_refs() == {"old"}
        destination.flush_revisions(target_repo)
        assert not _table(destination, "archive_records")
        readonly = MemoryStorage(tmp_path/"destination", read_only=True, catalogue_initializer=destination.catalogue_initializer)
        assert readonly.is_deleted("old")
        for op in (lambda: readonly.inherit_deletions(source), lambda: readonly.forget(target_repo, "next"), lambda: readonly.flush_revisions(target_repo)):
            with pytest.raises(PermissionError):
                op()


def test_corrupt_revision_family_refuses_without_tombstone(native_module, tmp_path):
    storage = _storage(tmp_path, native_module)
    with closing(storage.open()) as repo:
        _revision(repo, "old", ("next",))
        repo.database.execute_sql("UPDATE memory_revisions SET successors_json='{}' WHERE document_id='old'")
        with pytest.raises(NativeRevisionArchiveError) as failure:
            storage.forget(repo, "old")
        assert failure.value.receipt.stage is Stage.READ
        assert storage.deleted_refs() == set()


def test_archive_silent_trigger_refusal_is_not_success(native_module, tmp_path):
    storage = _storage(tmp_path, native_module)
    with closing(storage.open()) as repo:
        _revision(repo, "old", ("next",))
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER ignore_archive BEFORE INSERT ON archive_records BEGIN SELECT RAISE(IGNORE); END")
        with pytest.raises(NativeRevisionArchiveError) as failure:
            storage.flush_revisions(repo)
        assert failure.value.receipt.stage is Stage.WRITE
        assert failure.value.receipt.extent is Extent.NOT_APPLIED
        assert not _table(storage, "archive_records") and not _table(storage, "archive_fts")
        with storage.connection(write=True) as db:
            db.execute("DROP TRIGGER ignore_archive")
        storage.flush_revisions(repo)
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER ignore_forget BEFORE DELETE ON archive_records BEGIN SELECT RAISE(IGNORE); END")
        with pytest.raises(NativeRevisionArchiveError) as failure:
            storage.forget(repo, "next")
        assert failure.value.receipt.stage is Stage.WRITE
        assert failure.value.receipt.extent is Extent.NOT_APPLIED
        assert storage.deleted_refs() == set()
        assert len(_table(storage, "archive_records")) == 1


def test_noexcept_revision_archive_driver(tmp_path):
    import os
    from pathlib import Path
    import subprocess
    from pal.shared.text_search import jieba_fts_text

    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_revision_archive_driver" if build else None
    if driver is None or not driver.is_file():
        pytest.skip("native revision archive driver not built")
    storage = _storage(tmp_path, None)
    memcheck = os.environ.get("PAL_NATIVE_REVISION_ARCHIVE_MEMCHECK") == "1"
    with closing(storage.open()) as repo:
        _revision(repo, "old", ("next",))

        def invoke(operation, payload, expected=0, generation="initial"):
            command = [str(driver), str(tmp_path), str(int(operation)), generation,
                       json.dumps(payload, ensure_ascii=False), "fixture"]
            if memcheck:
                command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                           "--errors-for-leak-kinds=definite,indirect,possible", *command]
            result = subprocess.run(command, text=True, capture_output=True, timeout=40)
            assert result.returncode == expected, result.stderr
            if memcheck:
                assert "ERROR SUMMARY: 0 errors" in result.stderr
            stage, system, code, cleanup, extent = map(int, result.stdout.splitlines()[0].split())
            assert not system and not cleanup
            assert (stage == int(Stage.COMPLETE)) == (expected == 0)
            return extent, result.stdout.splitlines()[1:]

        extent, raw = invoke(Operation.UNARCHIVED, None)
        assert extent == Extent.NOT_APPLIED
        prepared = [[*json.loads(row), jieba_fts_text("Explicit interfaces")] for row in raw]
        stale = [list(row) for row in prepared]
        stale[0][1] += 1
        assert invoke(Operation.FLUSH, stale, 1)[0] == Extent.NOT_APPLIED
        assert invoke(Operation.FLUSH, prepared)[0] == Extent.COMMITTED
        assert len(invoke(Operation.HISTORY, {"deleted": [], "ref": "next"})[1]) == 1
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER refuse_forget BEFORE DELETE ON archive_records BEGIN SELECT RAISE(ABORT,'fixture'); END")
        assert invoke(Operation.FORGET, "next", 1)[0] == Extent.NOT_APPLIED
        assert storage.deleted_refs() == set()
        with storage.connection(write=True) as db:
            db.execute("DROP TRIGGER refuse_forget")
        assert invoke(Operation.FORGET, "next")[0] == Extent.COMMITTED
        assert storage.deleted_refs() == {"old", "next"}
