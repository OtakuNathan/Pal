"""Native read-only L3 inspection from the existing Memory generation catalogue."""
from contextlib import closing
import fcntl
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from pal.memory.storage import MemoryStorage
from tests.isolated_demo.developer.test_native_endpoint_inspect import app


def seed(root):
    (root / "pal.sqlite3").touch()
    storage = MemoryStorage(root)
    generation = storage.create_initial()
    repo = storage.open()
    try:
        repo.Fact.create(fact_id="one", summary="alpha", search_text="alpha")
        repo.Fact.create(fact_id="retired", lifecycle="retired")
        repo.Case.create(case_id="one", summary="beta", search_text="beta")
        repo.Topic.create(topic_id="a", document_id="fact:one", topic="茶", normalized_topic="茶")
        repo.Topic.create(topic_id="b", document_id="fact:retired", topic="old", normalized_topic="old")
        for index, (document, status) in enumerate(
            [("fact:one", "ready"), ("case:one", "pending"), ("fact:one", "stale")] +
            [("case:one", "failed")] * 7 + [("fact:retired", "failed"), ("fact:missing", "ready")]
        ):
            repo.Embedding.create(embedding_id=f"e{index:02}", document_id=document, embedding_kind=f"k{index}",
                model_name="模型", source_text_hash="fixture", index_status=status,
                last_error=("fixture 错误" if index % 2 else None), updated_at="2026-01-01T00:00:00+00:00")
    finally:
        repo.close()
    return storage, generation


def invoke(root, *extra, operation="inspect"):
    args = [str(app()), "memory", operation, "--runtime-root", str(root), *extra]
    if os.environ.get("PAL_NATIVE_L3_MEMCHECK") == "1":
        args = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *args]
    result = subprocess.run(args, capture_output=True, text=True, timeout=30,
                            env=dict(os.environ, PYTHONPATH="/not-a-python-runtime"))
    assert result.returncode != 99, result.stderr
    return result


def legacy(root, *extra, operation="inspect"):
    path = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not path:
        pytest.skip("pinned independent legacy checkout not supplied")
    checkout = Path(path).resolve()
    assert subprocess.check_output(["git", "-C", str(checkout), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    return subprocess.run([sys.executable, "-m", "pal.main", "memory", operation, "--runtime-root", str(root), *extra],
        cwd=checkout, env=dict(os.environ, PYTHONPATH=str(checkout / "src")), text=True, capture_output=True, timeout=15)


def snapshot(storage, generation):
    paths = [storage.catalog_path, storage.path(generation)]
    return {str(path): hashlib.sha256(path.read_bytes()).digest() for path in paths if path.is_file()}


@pytest.mark.parametrize("configuration", ["missing", "local_unicode", "remote_order", "legacy_url"])
def test_native_l3_inventory_matches_independent_legacy(tmp_path, configuration):
    storage, generation = seed(tmp_path)
    if configuration == "local_unicode":
        (tmp_path / "config.toml").write_text('[memory]\nembedding_ollama_model_name="模型🌈"\nembedding_model_revision="版本"\n'
            'embedding_text_processing_version="搜索"\nembedding_ollama_local_base_url="  localhost:11434///  "\n')
    elif configuration == "remote_order":
        (tmp_path / "config.toml").write_text('[memory]\nembedding_ollama_model_name="other"\n'
            'embedding_ollama_remote_base_urls=["a.invalid:123","https://b.invalid/","http://a.invalid:123/"]\n'
            'embedding_model_revision="rev"\n')
    elif configuration == "legacy_url":
        (tmp_path / "config.toml").write_text('[memory]\nembedding_ollama_remote_base_url="a.invalid:123,b.invalid:456"\n')
    journal = storage.root / "embedding-migration.json"
    public = {"run_id": "test", "stage": "completed", "refreshed": 2**150+1, "verification": {"nested": ["茶", None]}}
    journal.write_text(json.dumps({**public, "private_patch": "not public"}, ensure_ascii=False))
    before = snapshot(storage, generation)
    actual = invoke(tmp_path, "sqlite_vec_l3", "--json")
    assert actual.returncode == 0, actual.stderr
    value = json.loads(actual.stdout)
    state = value["state"]
    assert state["generation_id"] == generation and state["mounted"] is False and state["source"] == "offline_storage"
    assert state["migration"] == public and "private_patch" not in actual.stdout
    counts = state["inventory"]
    assert [counts[key] for key in ("fact_count","case_count","topic_count","embedding_count",
        "ready_embeddings","pending_embeddings","stale_embeddings","failed_embeddings","retryable_embeddings")] == [1,1,2,12,1,1,1,7,9]
    assert [item["embedding_id"] for item in counts["recent_embedding_errors"]] == ["e09","e08","e07","e06","e05"]
    assert snapshot(storage, generation) == before
    prior = legacy(tmp_path, "sqlite_vec_l3", "--json")
    assert prior.returncode == 0, prior.stderr
    assert json.loads(prior.stdout) == value
    providers = invoke(tmp_path, "--json", operation="providers")
    assert providers.returncode == 0, providers.stderr
    assert json.loads(providers.stdout) == value
    assert snapshot(storage, generation) == before


@pytest.mark.parametrize("case", ["missing_catalogue","missing_binding","other_provider","retired","collected",
                                  "invalid_generation","missing_db","missing_readers","exclusive_reader",
                                  "malformed_migration","duplicate_migration","migration_fifo","migration_symlink",
                                  "schema","malformed_config","held_lease","unknown_provider"])
def test_native_l3_inspection_refuses_without_partial_output(tmp_path, case):
    from pal.packages.process import runtime_lease
    storage, generation = seed(tmp_path)
    journal = storage.root / "embedding-migration.json"
    if case == "missing_catalogue":
        storage.catalog_path.rename(storage.catalog_path.with_suffix(".saved"))
    elif case in {"missing_binding","other_provider","retired","collected","invalid_generation"}:
        with closing(sqlite3.connect(storage.catalog_path)) as db, db:
            if case == "missing_binding":
                db.execute("DELETE FROM generation_bindings")
            elif case == "other_provider":
                db.execute("UPDATE generation_bindings SET provider_id='unattached_provider'")
            elif case == "retired":
                db.execute("UPDATE generations SET retired_at='fixture'")
            elif case == "collected":
                db.execute("UPDATE generations SET collected=1")
            else:
                for table in ("memory_head","generations","generation_bindings"):
                    db.execute(f"UPDATE {table} SET generation_id='../escape'")
    elif case == "missing_db":
        storage.path(generation).rename(storage.path(generation).with_suffix(".saved"))
    elif case == "missing_readers":
        (storage.path(generation).parent / "readers.lock").unlink()
    elif case == "malformed_migration":
        journal.write_text('{"invalid":')
    elif case == "duplicate_migration":
        journal.write_text('{"stage":"one","stage":"two"}')
    elif case == "migration_fifo":
        os.mkfifo(journal)
    elif case == "migration_symlink":
        target = tmp_path / "journal.json"
        target.write_text("{}")
        journal.symlink_to(target)
    elif case == "schema":
        with closing(sqlite3.connect(storage.path(generation))) as db, db:
            db.execute("DROP TABLE memory_topics")
    elif case == "malformed_config":
        (tmp_path / "config.toml").write_text("[broken")
    before = snapshot(storage, generation)
    if case == "held_lease":
        with runtime_lease(tmp_path):
            actual = invoke(tmp_path)
    elif case == "exclusive_reader":
        with (storage.path(generation).parent / "readers.lock").open("rb") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            actual = invoke(tmp_path)
    else:
        actual = invoke(tmp_path, *("unattached_provider",) if case == "unknown_provider" else ())
    assert actual.returncode == 2 and actual.stdout == "", actual
    diagnostics = [line.removeprefix("pal-native memory: ") for line in actual.stderr.splitlines() if line.startswith("pal-native memory: ")]
    if case == "held_lease" and not diagnostics:
        # A full native build now asks only the existing live owner. A
        # held lease without a reachable configuration socket must never
        # fall back to offline data or report a successful observation.
        response = [json.loads(line) for line in actual.stderr.splitlines() if line.startswith("{")]
        assert len(response) == 1 and response[0]["outcome"] == "not_submitted", actual.stderr
        assert snapshot(storage, generation) == before
        return
    assert len(diagnostics) == 1, actual.stderr
    expected = {"missing_catalogue":"catalogue","missing_binding":"binding","other_provider":"binding","retired":"binding",
        "collected":"binding","invalid_generation":"binding","missing_db":"generation","missing_readers":"readers",
        "exclusive_reader":"readers","malformed_migration":"migration","duplicate_migration":"migration",
        "migration_fifo":"migration","migration_symlink":"migration","schema":"inventory","malformed_config":"configuration",
        "held_lease":"root_lock","unknown_provider":"provider"}
    assert json.loads(diagnostics[0])["stage"] == expected[case]
    assert snapshot(storage, generation) == before
    with runtime_lease(tmp_path):
        pass


def test_native_l3_inspection_shared_generation_lease_and_unrelated_migration(tmp_path):
    storage, generation = seed(tmp_path)
    # A read-only L3 observation does not depend on the LLM endpoint
    # migration marker or an unrelated malformed dialogue option.
    (tmp_path / "endpoint-id-migration.json").write_text('{"fixture":"untouched"}')
    (tmp_path / "config.toml").write_text('[llm]\nrequest_timeout_seconds="unused"\n')
    journal = storage.root / "embedding-migration.json"
    journal.write_text(json.dumps({"stage":"copying", "run_id":"fixture", "error":None, "private_patch":"never"}))
    before = snapshot(storage, generation)
    with (storage.path(generation).parent / "readers.lock").open("rb") as lock:
        fcntl.flock(lock, fcntl.LOCK_SH)
        result = invoke(tmp_path)
        assert result.returncode == 0, result.stderr
        state = json.loads(result.stdout)["state"]
        assert state["migration"] == {"stage":"copying","run_id":"fixture","error":None}
        assert (tmp_path / "endpoint-id-migration.json").read_text() == '{"fixture":"untouched"}'
        with (storage.path(generation).parent / "readers.lock").open("rb") as other:
            with pytest.raises(BlockingIOError):
                fcntl.flock(other, fcntl.LOCK_EX | fcntl.LOCK_NB)
    assert snapshot(storage, generation) == before


@pytest.mark.parametrize("entry", ["catalogue", "generation", "readers"])
def test_native_l3_inspection_does_not_follow_replaced_storage_entry(tmp_path, entry):
    storage, generation = seed(tmp_path)
    path = {"catalogue":storage.catalog_path,"generation":storage.path(generation),
            "readers":storage.path(generation).parent / "readers.lock"}[entry]
    target = path.with_name(path.name + ".saved")
    path.rename(target)
    path.symlink_to(target)
    before = target.read_bytes()
    result = invoke(tmp_path)
    assert result.returncode == 2 and result.stdout == ""
    assert target.read_bytes() == before and path.is_symlink()


def test_native_l3_empty_generation_without_migration_journal(tmp_path):
    (tmp_path / "pal.sqlite3").touch()
    storage = MemoryStorage(tmp_path)
    generation = storage.create_initial()
    before = snapshot(storage, generation)
    result = invoke(tmp_path)
    assert result.returncode == 0, result.stderr
    state = json.loads(result.stdout)["state"]
    assert state["migration"] == {}
    assert state["inventory"] == {**dict.fromkeys(("fact_count","case_count","topic_count","embedding_count",
        "ready_embeddings","pending_embeddings","stale_embeddings","failed_embeddings","retryable_embeddings"),0),
        "recent_embedding_errors":[]}
    assert snapshot(storage, generation) == before


def test_native_l3_reads_only_committed_generation_rows(tmp_path):
    storage, generation = seed(tmp_path)
    baseline = invoke(tmp_path)
    assert baseline.returncode == 0, baseline.stderr
    with closing(sqlite3.connect(storage.path(generation))) as writer:
        writer.execute("BEGIN IMMEDIATE")
        writer.execute("UPDATE memory_facts SET lifecycle='retired' WHERE fact_id='one'")
        actual = invoke(tmp_path)
        assert actual.returncode == 0, actual.stderr
        assert json.loads(actual.stdout) == json.loads(baseline.stdout)
        writer.rollback()
    assert json.loads(invoke(tmp_path).stdout) == json.loads(baseline.stdout)


def test_native_l3_inventory_ff_lane_exact_receipts(tmp_path):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    driver = Path(build) / "native_l3_inventory_lane_driver" if build else None
    if driver is None or not driver.is_file():
        pytest.skip("native L3 inventory lane driver not built")
    storage, generation = seed(tmp_path)
    before = snapshot(storage, generation)
    command = [str(driver), str(tmp_path)]
    memcheck = os.environ.get("PAL_NATIVE_L3_MEMCHECK") == "1"
    if memcheck:
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
    result = subprocess.run(command, text=True, capture_output=True, timeout=30)
    assert result.returncode == 0, result.stderr
    if memcheck:
        assert "ERROR SUMMARY: 0 errors" in result.stderr
    assert snapshot(storage, generation) == before
