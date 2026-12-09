"""Independent FF copy and final publication through the real physical provider port."""
from __future__ import annotations

import json
import os
import selectors
import sqlite3
import subprocess

import pytest

from pal.memory.storage import MemoryStorage
from pal.memory.swap_state import SwapPhase
from pal.memory.swap_store import SwapStore
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_memory_index_refresh import SEED
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment

LATE = """
import json,sys
from pathlib import Path
from types import SimpleNamespace
from pal.core.runtime_config import RuntimeConfig
from pal.memory.embedding import build_ollama_embedding_provider_from_config
from pal.memory.contracts import L3CommitRequest,L3CorrectRequest
from pal.memory.storage import MemoryStorage
from pal.plugins.l3.sqlite_vec import SQLiteVecL3Plugin
root=Path(sys.argv[1])
storage=MemoryStorage(root)
provider=SQLiteVecL3Plugin(service=SimpleNamespace(project_mutation=lambda _:None,remove_projected_entries=lambda _:None),repository=storage.open(),
    embedding_provider=build_ollama_embedding_provider_from_config(RuntimeConfig.load(root)))
result=provider.commit(L3CommitRequest(kind='fact', title='late', summary='late', search_text='late'))
assert result.status=='ok'
corrected=provider.correct(L3CorrectRequest(result.document_id,summary='late correction'))
assert corrected.status=='ok'
provider.close()
print(json.dumps({'id':corrected.document_id,'old':result.document_id}))
"""


@pytest.mark.parametrize("mode", ["late", "pause", "stale", "publication-failure", "bind-failure", "identity", "snapshot-failure"])
def test_independent_generation_worker(provider, tmp_path, mode):
    model_url, *_ = provider
    root = tmp_path / "runtime"
    _seed(root, model_url)
    _legacy(root, SEED, {})
    storage = MemoryStorage(root)
    store = SwapStore(storage)
    profile = storage.generation_profile("initial")
    job = store.create("sqlite_vec_l3", "sqlite_vec_l3", profile, source_generation="initial")
    driver = _build() / "native_python_channel_driver"
    if not driver.is_file():
        pytest.skip("actual native language worker build not supplied")

    def command(action):
        args = [str(driver), "--swap-worker", str(root), job.job_id, action]
        if os.environ.get("PAL_NATIVE_SWAP_GENERATION_MEMCHECK") == "1":
            args = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--track-fds=yes", *args]
            if log := os.environ.get("PAL_NATIVE_SWAP_GENERATION_MEMCHECK_LOG"):
                args.insert(1, f"--log-file={log}")
        return args

    def run(action):
        result = subprocess.run(command(action), env=_edge_environment(), text=True, capture_output=True, timeout=90)
        assert result.returncode == 0, (result.stdout, result.stderr)
        return [json.loads(line) for line in result.stdout.splitlines()]

    if mode == "snapshot-failure":
        # The native candidate reservation and physical backup commit,
        # but journal cursor settlement refuses. The actual raw
        # reservation (not the pre-reservation job) owns the error.
        with storage.connection(write=True) as db:
            db.execute("CREATE TRIGGER refuse_cursor BEFORE UPDATE ON memory_swap_jobs WHEN NEW.candidate_generation=OLD.candidate_generation AND json_extract(NEW.state_json,'$.cursor')<>json_extract(OLD.state_json,'$.cursor') BEGIN SELECT RAISE(ABORT,'fixture'); END")
        receipt=run("generation-finish")[0]
        durable=store.load(job.job_id)
        assert receipt["stage"]==5 and durable.phase is SwapPhase.COPYING and durable.cursor==0,receipt
        assert durable.candidate_generation and storage.path(durable.candidate_generation).is_file()
        assert durable.error=="Native migration snapshot refused" and storage.current()=="initial"
        with storage.connection(write=True) as db:
            db.execute("DROP TRIGGER refuse_cursor")
        final=run("generation-finish")[-1]
        assert final["stage"]==1 and storage.current()!=durable.candidate_generation
        return
    if mode == "identity":
        with (root / "config.toml").open("a") as stream:
            stream.write('\n[memory]\nembedding_ollama_model_name="other-model"\n')
        event = run("generation-finish")[0]
        assert event["stage"] == 3 and store.load(job.job_id) == job, event
        return
    if mode == "pause":
        receipts = run("generation-pause")
        assert receipts[0]["stage"] == 0 and receipts[-1]["event"] == "paused", receipts
        before = store.load(job.job_id)
        assert before.paused and before.phase is SwapPhase.CATCHING_UP and storage.current() == "initial"
        events = run("generation-finish")
        assert events[-1]["stage"] == 1 and events[-1]["released"], events
        assert storage.current() != before.candidate_generation
        assert store.load(job.job_id).phase is SwapPhase.COMMITTED
        return

    process = subprocess.Popen(command("generation-wait"), env=_edge_environment(), text=True,
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        assert process.stdout is not None and process.stdin is not None
        with selectors.DefaultSelector() as selector:
            selector.register(process.stdout, selectors.EVENT_READ)
            assert selector.select(30), "native copy did not join"
        copied_line = process.stdout.readline()
        if not copied_line:
            _, err = process.communicate(timeout=5)
            pytest.fail(f"native copy exited before receipt: {err}")
        first = json.loads(copied_line)
        assert first["stage"] == 0, first
        copied = store.load(job.job_id)
        assert copied.phase is SwapPhase.CATCHING_UP and storage.current() == "initial" and not storage.is_frozen("initial")
        if mode == "stale":
            store.pause(job.job_id)
        else:
            _legacy(root, LATE, {})
        if mode == "publication-failure":
            with storage.connection(write=True) as db:
                db.execute("CREATE TRIGGER refuse_publish BEFORE UPDATE ON memory_head BEGIN SELECT RAISE(ABORT,'fixture'); END")
        if mode == "bind-failure":
            with sqlite3.connect(storage.path(copied.candidate_generation)) as db:
                db.execute("CREATE TRIGGER refuse_bind BEFORE INSERT ON memory_embedding_configuration BEGIN SELECT RAISE(ABORT,'fixture'); END")
        out, err = process.communicate("go\n", timeout=60)
        assert process.returncode == 0, (out, err)
        final = json.loads(out.splitlines()[-1])
        durable = store.load(job.job_id)
        if mode == "stale":
            assert final["stage"] == 10 and storage.current() == "initial" and durable.paused, final
        elif mode == "publication-failure":
            assert final["stage"] == 15 and final["publication"] == 0 and final["released"], final
            assert storage.current() == "initial" and durable.phase is SwapPhase.READY and not storage.is_frozen("initial")
            with storage.connection() as db:
                assert db.execute("SELECT count(*) FROM archive_records").fetchone()[0] == 0
        elif mode == "bind-failure":
            assert final["stage"] == 16 and final["publication"] == 1 and final["released"], final
            assert storage.current() == copied.candidate_generation and durable.phase is SwapPhase.COMMITTED
            assert storage.is_retired("initial") and not storage.is_frozen("initial")
            # A failed physical binding must not turn the committed head
            # back into a private candidate or permit another publication.
            assert run("generation-finish")[0]["stage"] == 2
        else:
            assert final["stage"] == 1 and final["publication"] == 1 and final["released"], final
            assert storage.current() == copied.candidate_generation and durable.phase is SwapPhase.COMMITTED
            with sqlite3.connect(storage.path(storage.current())) as db:
                assert db.execute("SELECT count(*) FROM memory_facts WHERE lifecycle='active'").fetchone()[0] == 3
                assert db.execute("SELECT count(*) FROM memory_facts WHERE summary='late correction'").fetchone()[0] == 1
            with storage.connection() as db:
                assert db.execute("SELECT count(*) FROM archive_records").fetchone()[0] == 1
    finally:
        if process.poll() is None:
            process.kill()
            process.communicate(timeout=5)


def test_independent_generation_new_job_without_python_manager(provider, tmp_path):
    model_url, *_ = provider
    root = tmp_path / "runtime"
    _seed(root, model_url)
    _legacy(root, SEED, {})
    storage = MemoryStorage(root)
    with storage.connection() as db:
        assert db.execute("SELECT 1 FROM sqlite_master WHERE name='memory_swap_jobs'").fetchone() is None
    driver = _build() / "native_python_channel_driver"
    if not driver.is_file():
        pytest.skip("actual native language worker build not supplied")
    result = subprocess.run([str(driver), "--swap-worker", str(root), "unused", "generation-new"],
                            env=_edge_environment(), text=True, capture_output=True, timeout=90)
    assert result.returncode == 0, (result.stdout, result.stderr)
    prepared, final = [json.loads(line) for line in result.stdout.splitlines()]
    assert prepared["stage"] == 0 and prepared["creation"] == 1, prepared
    assert final["stage"] == 1 and final["publication"] == 1 and final["released"], final
    row = json.loads(final["job"])
    assert row["job_id"].startswith("swap_") and len(row["job_id"]) == 37
    assert row["candidate_generation"] == storage.current() and row["target_provider"] == "sqlite_vec_l3"
    assert SwapStore(storage).load(row["job_id"]).phase is SwapPhase.COMMITTED
