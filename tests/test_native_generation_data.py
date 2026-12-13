"""Actual native clone, delta replay and byte-exact legacy digest evidence."""
from __future__ import annotations

from contextlib import closing
import fcntl
import json
import math
import os
from pathlib import Path
import random
import sqlite3
import struct
import subprocess
import sys

import pytest

from pal.memory import change_capture
from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
from pal.memory.native_generation_data import DataExtent, DataStage, NativeGenerationDataError
from pal.memory.storage import MemoryStorage
from tests.test_native_live_bridge import native_module  # noqa: F401


def _seed(storage):
    storage.create_initial()
    with closing(storage.open()) as repo:
        repo.Fact.create(fact_id="a", summary='中文\0\n"\\\t\u2028😀', payload_blob={"nested": [1, "雪"]})
        repo.Case.create(case_id="b", summary="case")
        repo.Topic.create(topic_id="t", document_id="fact:a", topic="API", normalized_topic="api")
        db = repo.database.connection()
        db.execute("INSERT INTO memory_mutations VALUES('m','hash','fact:a')")
        db.execute("INSERT INTO memory_batch_receipts VALUES('batch','hash','[]')")
        db.execute("INSERT INTO memory_revisions VALUES('fact:a',1,'{}','[]','fixture',0)")


def _change(storage):
    with closing(storage.open("initial")) as repo:
        with repo.write_transaction():
            repo.Fact.update(summary="changed").where(repo.Fact.fact_id == "a").execute()
            repo.Case.delete().where(repo.Case.case_id == "b").execute()
            repo.Fact.create(fact_id="c", summary="new")
            db = repo.database.connection()
            db.execute("UPDATE memory_mutations SET request_hash='new hash' WHERE mutation_id='m'")
            db.execute("DELETE FROM memory_batch_receipts WHERE batch_id='batch'")
            db.execute("UPDATE memory_revisions SET revision=2 WHERE document_id='fact:a'")


def _digest(path):
    with closing(sqlite3.connect(path)) as db:
        return change_capture.content_digest(db)


def _oracle(operation, source, target=None, after=0):
    legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not legacy:
        if operation == "snapshot":
            return change_capture.snapshot(source, target)
        with closing(sqlite3.connect(target if operation == "replay" else source)) as db:
            if operation == "digest":
                return change_capture.content_digest(db)
            with db:
                cursor, docs = change_capture.replay(source, db, after)
                return [cursor, sorted(docs)]
    assert subprocess.check_output(["git", "-C", legacy, "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    code = '''
import json,sys,sqlite3
from pathlib import Path
from contextlib import closing
from pal.memory import change_capture as c
op,source,target,after=sys.argv[1:]
if op=="snapshot":
    answer=c.snapshot(Path(source),Path(target))
elif op=="digest":
    with closing(sqlite3.connect(source)) as db:
        answer=c.content_digest(db)
else:
    with closing(sqlite3.connect(target)) as db, db:
        cursor,docs=c.replay(Path(source),db,int(after))
        answer=[cursor,sorted(docs)]
print(json.dumps(answer))
'''
    return json.loads(subprocess.check_output([sys.executable, "-c", code, operation, str(source), str(target or ""), str(after)],
                                   cwd=legacy, env={**os.environ, "PYTHONPATH": str(Path(legacy) / "src")}, timeout=30))


def test_actual_native_generation_data_matches_independent_portable(native_module, tmp_path, monkeypatch):
    store = MemoryStorage(tmp_path)
    _seed(store)
    owner = NativeMemoryCatalogueInitialization(native_module).data_owner
    source = store.path("initial")
    oracle_path = tmp_path / "portable.sqlite3"
    expected_cursor = _oracle("snapshot", source, oracle_path)
    expected_digest = _oracle("digest", source)
    before = source.read_bytes()
    receipt = owner.snapshot(tmp_path, "initial", "candidate", reserve=True)
    assert receipt.cursor == expected_cursor
    assert source.read_bytes() == before
    assert owner.proof(tmp_path, "candidate").digest == expected_digest
    assert owner.proof(tmp_path, "initial").digest == expected_digest
    _change(store)
    expected_cursor, expected_docs = _oracle("replay", source, oracle_path, expected_cursor)
    # Native data operations don't consult Python row-copy/digest helpers.
    def unexpected(*args, **kwargs):
        pytest.fail("native data operation used portable change capture")
    with monkeypatch.context() as patched:
        for name in ("snapshot", "replay", "cursor", "content_digest"):
            patched.setattr(change_capture, name, unexpected)
        actual = owner.replay(tmp_path, "initial", "candidate", receipt.cursor)
        assert actual.cursor == expected_cursor and list(actual.documents) == expected_docs
        assert owner.cursor(tmp_path, "initial") == expected_cursor
        native_digest = owner.proof(tmp_path, "candidate").digest
    assert native_digest == _oracle("digest", oracle_path) == _oracle("digest", source)
    assert set(expected_docs) == {"case:b", "fact:a", "fact:c"}
    assert store.current() == "initial"


def test_native_candidate_rejects_busy_and_never_overwrites(native_module, tmp_path):
    store = MemoryStorage(tmp_path)
    _seed(store)
    owner = NativeMemoryCatalogueInitialization(native_module).data_owner
    receipt = owner.snapshot(tmp_path, "initial", "candidate", reserve=True)
    before = _digest(store.path("candidate"))
    with pytest.raises(NativeGenerationDataError) as failed:
        owner.snapshot(tmp_path, "initial", "candidate")
    assert failed.value.receipt.stage is DataStage.GENERATION and not failed.value.receipt.created
    assert _digest(store.path("candidate")) == before
    _change(store)
    with (store.path("candidate").parent / "writer.lock").open("rb") as writer:
        fcntl.flock(writer, fcntl.LOCK_EX)
        with pytest.raises(NativeGenerationDataError) as failed:
            owner.replay(tmp_path, "initial", "candidate", receipt.cursor)
        assert failed.value.receipt.stage is DataStage.LEASE
    assert _digest(store.path("candidate")) == before
    with closing(sqlite3.connect(store.path("initial"))) as db, db:
        db.execute("INSERT INTO memory_change_log(table_name,row_key) VALUES('not_a_content_table','x')")
    with pytest.raises(NativeGenerationDataError) as failed:
        owner.replay(tmp_path, "initial", "candidate", receipt.cursor)
    assert failed.value.receipt.stage is DataStage.REPLAY and failed.value.receipt.candidate is DataExtent.NOT_APPLIED
    assert _digest(store.path("candidate")) == before
    with closing(sqlite3.connect(store.path("initial"))) as db, db:
        db.execute("DELETE FROM memory_change_log WHERE table_name='not_a_content_table'")
    owner.replay(tmp_path, "initial", "candidate", receipt.cursor)
    assert _digest(store.path("candidate")) == _digest(store.path("initial"))


def test_native_snapshot_of_frozen_source_is_private_writable(native_module, tmp_path):
    store = MemoryStorage(tmp_path, catalogue_initializer=NativeMemoryCatalogueInitialization(native_module))
    _seed(store)
    with closing(store.open()) as source:
        source.freeze()
        try:
            with closing(store.candidate(source)) as candidate:
                assert source.owns_write_fence
                assert candidate.database.execute_sql("SELECT writable FROM memory_generation_guard").fetchone() == (1,)
                assert source.database.execute_sql("SELECT writable FROM memory_generation_guard").fetchone() == (0,)
                assert candidate.get_fact("a") is not None
                assert store.current() == "initial"
        finally:
            source.thaw()


def test_native_workspace_recapture_and_offline_export(native_module, tmp_path):
    store = MemoryStorage(tmp_path, catalogue_initializer=NativeMemoryCatalogueInitialization(native_module))
    _seed(store)
    with closing(store.open()) as source:
        run = tmp_path / "memory" / "runs" / "fixture" / "source.sqlite3"
        dry = tmp_path / "dry" / "memory" / "source.sqlite3"
        store.snapshot(source, run)
        assert _digest(run) == _digest(store.path("initial"))
        _change(store)
        store.snapshot(source, run)
        store.snapshot(source, dry)
        assert _digest(run) == _digest(dry) == _digest(store.path("initial"))
        alias = tmp_path / "alias" / "source.sqlite3"
        alias.parent.mkdir()
        os.link(store.path("initial"), alias)
        with pytest.raises(NativeGenerationDataError) as failed:
            store.snapshot(source, alias)
        assert failed.value.receipt.stage is DataStage.GENERATION
        assert _digest(store.path("initial")) == _digest(run)


def test_retained_native_generation_data_binding(native_module, tmp_path, monkeypatch):
    store = MemoryStorage(tmp_path)
    _seed(store)
    owner = NativeMemoryCatalogueInitialization(native_module).data_owner
    monkeypatch.setattr(native_module, "memory_generation_data", None)
    assert owner.proof(tmp_path, "initial").digest == _digest(store.path("initial"))
    with pytest.raises(RuntimeError, match="native memory generation data contract unavailable"):
        NativeMemoryCatalogueInitialization(native_module)


def _driver():
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_generation_data_driver" if build else None
    if driver is None or not driver.exists():
        pytest.skip("native generation data driver not built")
    return driver


def test_native_float_digest_lexemes():
    rng = random.Random(31)
    values = [0., -0., 1e-4, 1e-5, 1e15, 1e16, math.nan, math.inf, -math.inf]
    values += [struct.unpack(">d", rng.getrandbits(64).to_bytes(8, "big"))[0] for _ in range(20000)]
    actual = subprocess.run([str(_driver()), "--float"], text=True,
                            input="".join(repr(value) + "\n" for value in values), capture_output=True, check=True).stdout.splitlines()
    assert actual == [json.dumps(value) for value in values]


@pytest.mark.parametrize("kind", ["snapshot", "replay", "invalid", "frozen", "binary", "missing", "workspace"])
def test_noexcept_generation_data_driver(tmp_path, kind):
    driver = _driver()
    store = MemoryStorage(tmp_path)
    _seed(store)
    memcheck = os.environ.get("PAL_NATIVE_GENERATION_DATA_MEMCHECK") == "1"
    def run(op, source, target, after, success):
        command = [str(driver), str(tmp_path), str(op), source, target, str(after), "stamp"]
        if memcheck:
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                       "--errors-for-leak-kinds=definite,indirect,possible", *command]
        result = subprocess.run(command, text=True, capture_output=True, timeout=40)
        assert result.returncode == (0 if success else 1), result.stderr
        if memcheck:
            assert "ERROR SUMMARY: 0 errors" in result.stderr
        row = result.stdout.splitlines()[0].split()
        assert int(row[4]) == 0
        return row
    if kind == "missing":
        assert int(run(0, "absent", "", 0, False)[0]) == 2
        return
    if kind == "workspace":
        path = tmp_path / "workspace" / "source.sqlite3"
        path.parent.mkdir()
        assert run(5, "initial", str(path), 0, True)[5:8] == ["1", "0", "1"]
        _change(store)
        assert run(5, "initial", str(path), 0, True)[5:8] == ["1", "0", "0"]
        assert _digest(path) == _digest(store.path("initial"))
        return
    if kind == "binary":
        with closing(sqlite3.connect(store.path("initial"))) as db, db:
            db.execute("UPDATE memory_facts SET payload_blob=?", (b"binary",))
        assert int(run(1, "initial", "", 0, False)[0]) == 12
        return
    receipt = run(4, "initial", "candidate", 0, True)
    assert receipt[5:8] == ["1", "1", "1"]
    previous = _digest(store.path("candidate"))
    if kind == "snapshot":
        assert run(1, "candidate", "", 0, True)[9] == previous
        return
    _change(store)
    if kind == "invalid":
        with closing(sqlite3.connect(store.path("initial"))) as db, db:
            db.execute("INSERT INTO memory_change_log(table_name,row_key) VALUES('bad','x')")
    elif kind == "frozen":
        with closing(sqlite3.connect(store.path("candidate"))) as db, db:
            db.execute("UPDATE memory_generation_guard SET writable=0")
    result = run(3, "initial", "candidate", int(receipt[8]), kind == "replay")
    if kind == "replay":
        assert result[5] == "1"
        assert _digest(store.path("candidate")) == _digest(store.path("initial"))
    else:
        assert result[5] == "0"
        assert _digest(store.path("candidate")) == previous
