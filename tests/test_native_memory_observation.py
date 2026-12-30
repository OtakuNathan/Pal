"""Memory observations through the installed private resident and real tool calls."""
import fcntl
import json
import sqlite3

from tests.native_service_fixture import installed_services
from tests.test_native_plugin_management import plugin_inspector  # noqa: F401


def test_memory_observation_respects_reader_lease_and_current_turn(plugin_inspector):
    root, url, invoke, _ = plugin_inspector

    def observe():
        return json.loads(invoke("inspect_memory_state").removeprefix("Memory hub:\n"))

    with installed_services(root, url, memory=True):
        first = observe()
        assert first["l1_count"] == 1 and first["l2_count"] == 0
        assert first["active_provider"]["counts"]["fact_count"] == 2
        assert first["active_provider"]["read_only"] is False
        generation = root / "memory/generations/initial"
        with (generation / "readers.lock").open("rb") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            partial = observe()
            assert partial["l1_count"] == 2 and partial["active_provider"] is None
            assert partial["diagnostics"]["partial"]
            assert "active_provider" in partial["diagnostics"]["unavailable_sections"]
        restored = observe()
        assert restored["l1_count"] == 3 and restored["active_provider"] == first["active_provider"]
        with sqlite3.connect(root / "memory/archive.sqlite3") as conn:
            conn.execute("UPDATE generation_bindings SET profile_json=? WHERE generation_id='initial'",
                         (json.dumps({"model_name": "mismatch"}),))
        assert observe()["active_provider"]["read_only"] is True


def test_memory_observation_without_bound_provider(plugin_inspector):
    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, "checklist"):
        result = json.loads(invoke("inspect_memory_state").removeprefix("Memory hub:\n"))
        assert result["active_provider"] is None and result["active_l3_provider"] is None
        assert result["available_l3_providers"] == []
        assert result["l1_count"] == 1
        assert "invalid_arguments" in invoke("inspect_memory_state", bogus=True)
        assert "No memory archive is available." in invoke("read_memory_history", query="no storage")
        assert not (root / "memory/archive.sqlite3").exists()


def test_native_memory_history_filters_and_rechecks_binding(plugin_inspector):
    from contextlib import closing

    from pal.memory.storage import MemoryStorage
    from tests.test_native_revision_archive import _revision

    root, url, invoke, _ = plugin_inspector

    def read(**arguments):
        return invoke("read_memory_history", **arguments)

    def items(**arguments):
        raw = read(**arguments)
        assert "original_index" not in raw and "private" not in raw
        result = json.loads(raw.removeprefix("Historical memory originals:\n"))
        assert result["historical"] is True and all(row["historical"] for row in result["items"])
        return [row["document"]["document_id"] for row in result["items"]]

    with installed_services(root, url, memory=True):
        storage = MemoryStorage(root)
        with closing(storage.open()) as repo:
            _revision(repo, "fact:old", ("fact:new",))
            storage.flush_revisions(repo)
            _revision(repo, "fact:new", title="Pending example")
        assert items(mem_ref="fact:new", query="ignored", limit=1) == ["fact:old", "fact:new"]
        assert items(query="EXPLICIT interfaces") == ["fact:old"]
        assert items(query="pending") == ["fact:new"]
        assert items(query="便捷检索") == ["fact:old", "fact:new"]
        assert items(query="中文", limit=1) == ["fact:old"]
        assert items() == []
        assert "invalid_arguments" in read(limit=0)
        assert "invalid_arguments" in read(limit=True)
        assert "invalid_arguments" in read(limit=51)
        assert "invalid_arguments" in read(query=42)
        with storage.connection(write=True) as db:
            db.execute("INSERT INTO deleted_memories VALUES ('fact:old','now')")
        assert items(mem_ref="fact:old") == []
        assert items(query="中文") == ["fact:new"]
        with storage.connection(write=True) as db:
            db.execute("UPDATE generation_bindings SET provider_id='another' WHERE generation_id='initial'")
        assert "archive_read_failed" in read(mem_ref="fact:new")
        assert "archive_snapshot_failed" in read(query="pending")
        with storage.connection(write=True) as db:
            db.execute("UPDATE generation_bindings SET provider_id='sqlite_vec_l3' WHERE generation_id='initial'")
    ready = {}
    with installed_services(root, url, memory=True, restart=True, ready_event=ready):
        assert ready["restored"]
        assert items(mem_ref="fact:new") == ["fact:new"]
        assert str(2**100) in read(query="pending")


def test_authorized_commit_reconciles_lost_settlement(plugin_inspector):
    _exercise_commit(plugin_inspector, True)


def test_authorized_commit_requires_exact_approval(plugin_inspector):
    _exercise_commit(plugin_inspector, False)


def _exercise_commit(plugin_inspector, lose_settlement):
    from tests.isolated_demo.developer.test_native_memory_review_control import SEED, _legacy, _provider_rows, _rows

    root, url, invoke, _ = plugin_inspector
    with installed_services(root, url, memory=True):
        staged = _legacy(root, SEED.replace("'fixture-memory'", "'sqlite_vec_l3'"), "authorized")
        batch = staged["own"]["batch_id"]
        before = _provider_rows(root)

        def commit(key=batch, **extra):
            raw = invoke("commit_memory_candidates", batch_id=key, **extra)
            assert "private" not in raw and "provider_result" not in raw
            return raw

        assert "not found" in commit("unknown")
        assert "authorization" in commit(staged["foreign"]["batch_id"])
        assert "invalid_arguments" in commit(decision="submit")
        catalog = root / "memory/archive.sqlite3"
        with sqlite3.connect(catalog) as db:
            db.execute("UPDATE memory_reviews SET state_json=json_set(state_json,'$.authorization',?) WHERE batch_id=?",
                       ("0" * 64, batch))
        assert "authorization" in commit()
        assert _provider_rows(root) == before
        with sqlite3.connect(catalog) as db:
            db.execute("UPDATE memory_reviews SET state_json=? WHERE batch_id=?", (json.dumps(staged["own"]), batch))
            if lose_settlement:
                db.execute("""CREATE TRIGGER lose BEFORE UPDATE ON memory_reviews
                           WHEN json_extract(NEW.state_json,'$.status')='completed'
                           BEGIN SELECT RAISE(ABORT,'fixture'); END""")
        if lose_settlement:
            failed = commit()
            assert "[settlement_unconfirmed]" in failed and "/memory_review" in failed
            assert "Outcome unconfirmed. Check the affected state before retrying." in failed
            assert _rows(root)[batch]["status"] == "authorized"
            committed = _provider_rows(root)
            with sqlite3.connect(catalog) as db:
                db.execute("DROP TRIGGER lose")
        raw = commit()
        value = json.loads(raw.removeprefix("Memory review batch commit:\n"))
        assert value["accepted"] == 1 and value["skipped"] == 0 and value["status"] == "ok"
        assert len(value["references"]) == 1 and value["references"][0].startswith("fact:")
        if lose_settlement:
            assert _provider_rows(root) == committed
        else:
            assert value["item_receipts"][0].endswith(value["references"][0])
            committed = _provider_rows(root)
        assert len(committed["facts"]) == len(before["facts"]) + 1
        assert len(committed["receipts"]) == len(before["receipts"]) + 1
        assert _rows(root)[batch]["status"] == "completed"
        assert commit() == raw
        assert _provider_rows(root) == committed
