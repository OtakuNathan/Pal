"""Actual standalone Native journal, durable evidence and legacy record compatibility."""
from __future__ import annotations

from contextlib import closing
from copy import deepcopy
import hashlib
import json
import os
from pathlib import Path
import subprocess
from uuid import uuid4

import pytest

from pal.memory.embedding_migration import _render_config, _save
from pal.memory.native_embedding_journal import Operation
from pal.memory.storage import MemoryStorage

VERIFY = "documents_unchanged_vectors_complete_self_retrieval_checked"
PROFILE = {"provider_id": "fixture", "model_name": "new", "model_revision": None,
           "text_processing_version": "search_text_v1", "configuration_fingerprint": "fixture:new"}


def sha(text):
    return hashlib.sha256(text.encode()).hexdigest()


def call(root, operation, expected="", state=None, *, ok=True):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("standalone Native build not supplied")
    driver = Path(build) / "native_embedding_journal_driver"
    if not driver.is_file():
        pytest.fail("embedding journal driver not built")
    args = [str(driver), str(root), str(int(operation)), expected]
    if os.environ.get("PAL_NATIVE_JOURNAL_MEMCHECK"):
        args = ["valgrind", "--leak-check=full", "--show-leak-kinds=all",
                "--errors-for-leak-kinds=definite,indirect,possible", "--error-exitcode=99", *args]
    raw = "" if state is None else state if isinstance(state, str) else json.dumps(state)
    result = subprocess.run(args, input=raw, text=True, capture_output=True, timeout=30)
    assert result.returncode == (0 if ok else 1), (result.stdout, result.stderr)
    reply = json.loads(result.stdout)
    if ok and reply["record"]:
        assert sha(reply["record"]) == reply["token"]
    return reply


def setup(root):
    storage = MemoryStorage(root)
    storage.create_initial()
    before = '[core]\nuntouched = "keep"\n[memory]\nembedding_ollama_model_name = "old"\n'
    (root / "config.toml").write_text(before)
    patch = {"model_name": "new"}
    target = _render_config(before, patch)
    state = {"run_id": uuid4().hex, "stage": "creating", "patch": patch,
             "source_generation": storage.current(), "candidate_generation": None,
             "target_identity": PROFILE.copy(), "config_before_digest": sha(before),
             "config_target_digest": sha(target), "refreshed": 0, "remote_only": False}
    return storage, state, before, target


def paths(root, state):
    head = root / "memory" / "embedding-migration.json"
    archive = head.parent / "embedding-migrations"
    return head, archive / (state["run_id"] + ".json"), archive / (state["run_id"] + ".config-before.toml")


def test_real_head_backup_resume_and_complete(tmp_path):
    storage, state, before, target = setup(tmp_path)
    head, mirror, backup = paths(tmp_path, state)
    assert not call(tmp_path, Operation.READ)["record"]
    started = call(tmp_path, Operation.START, state=state)
    assert started["extent"] == 1
    assert json.loads(head.read_text()) == state and mirror.read_bytes() == head.read_bytes()
    assert backup.read_text() == before
    assert backup.stat().st_mode & 0o777 == 0o600
    prior = started["token"]
    nonexistent = {**state, "stage": "preparing_indexes", "candidate_generation": "missing"}
    assert call(tmp_path, Operation.CANDIDATE, prior, nonexistent, ok=False)["extent"] == 0
    with closing(storage.open(read_only=True)) as original:
        repo = storage.candidate(original)
    try:
        state.update(stage="preparing_indexes", candidate_generation=repo.generation_id)
        prepared = call(tmp_path, Operation.CANDIDATE, prior, state)
        token = prepared["token"]
        bad = {**state, "candidate_generation": "other"}
        assert call(tmp_path, Operation.NOTE, token, bad, ok=False)["extent"] == 0
        assert call(tmp_path, Operation.NOTE, prior, state, ok=False)["extent"] == 0
        state.update(model_digest="sha256:fixture")
        token = call(tmp_path, Operation.PIN, token, state)["token"]
        state["stage"] = "reindexing"
        token = call(tmp_path, Operation.REBUILD, token, state)["token"]
        state.update(refreshed=2, inventory={"ready_embeddings": 2})
        token = call(tmp_path, Operation.PROGRESS, token, state)["token"]
        lower = {**state, "refreshed": 1}
        call(tmp_path, Operation.PROGRESS, token, lower, ok=False)
        state.update(stage="publishing", verification=VERIFY)
        token = call(tmp_path, Operation.VERIFY, token, state)["token"]
        future = {**state, "stage": "configuring"}
        call(tmp_path, Operation.PUBLISHED, token, future, ok=False)
        assert storage.current() == state["source_generation"]
        # Exercise the real legacy publication as an independent effect owner.
        repo.database.execute_sql("INSERT OR REPLACE INTO memory_embedding_space VALUES(1,?,NULL)", (json.dumps(PROFILE),))
        storage.publish_reindexed(repo, source_generation=state["source_generation"], profile=PROFILE)
        state = future
        token = call(tmp_path, Operation.PUBLISHED, token, state)["token"]
        complete = {**state, "stage": "completed", "config_after_digest": sha(target), "error": ""}
        call(tmp_path, Operation.FINISH, token, complete, ok=False)
        assert json.loads(head.read_text()) == state
        (tmp_path / "config.toml").write_text(target)
        receipt = call(tmp_path, Operation.FINISH, token, complete)
        assert receipt["extent"] == 1
        assert json.loads(head.read_text()) == complete
        assert mirror.read_bytes() == head.read_bytes() and backup.read_text() == before
        call(tmp_path, Operation.NOTE, receipt["token"], complete, ok=False)
        assert call(tmp_path, Operation.RECOVER)["token"] == receipt["token"]
    finally:
        repo.close()


def test_archival_failure_is_committed_head_and_explicit_recovery(tmp_path):
    _, state, before, _ = setup(tmp_path)
    head, mirror, backup = paths(tmp_path, state)
    mirror.mkdir(parents=True)
    result = call(tmp_path, Operation.START, state=state, ok=False)
    assert result["extent"] == 1
    assert json.loads(head.read_text()) == state and backup.read_text() == before
    observed = call(tmp_path, Operation.READ)
    note = {**state, "error": "test"}
    call(tmp_path, Operation.NOTE, observed["token"], note, ok=False)
    mirror.rmdir()
    recovered = call(tmp_path, Operation.RECOVER)
    assert recovered["token"] == observed["token"]
    assert mirror.read_bytes() == head.read_bytes()
    call(tmp_path, Operation.NOTE, recovered["token"], note)
    assert json.loads(head.read_text()) == note


def test_native_admits_legacy_record_and_repairs_stale_archive(tmp_path):
    _, state, before, _ = setup(tmp_path)
    head, mirror, backup = paths(tmp_path, state)
    backup.parent.mkdir()
    backup.write_text(before)
    _save(tmp_path, state)
    old_head = head.read_bytes()
    mirror.write_text("{}")
    recovered = call(tmp_path, Operation.RECOVER)
    assert recovered["token"] == hashlib.sha256(old_head).hexdigest()
    assert head.read_bytes() == mirror.read_bytes() == old_head
    state["error"] = "fixture interruption"
    call(tmp_path, Operation.NOTE, recovered["token"], state)
    assert json.loads(head.read_text()) == state


@pytest.mark.parametrize("fault", ["bad_target", "bad_before", "bad_run", "wrong_source", "duplicate", "wrong_stage"])
def test_invalid_initial_record_does_not_publish(tmp_path, fault):
    _, state, _, _ = setup(tmp_path)
    head, _, backup = paths(tmp_path, state)
    raw = None
    if fault == "bad_target":
        state["config_target_digest"] = sha("wrong target")
    elif fault == "bad_before":
        state["config_before_digest"] = sha("wrong before")
    elif fault == "bad_run":
        state["run_id"] = "../unexpected"
    elif fault == "wrong_source":
        state["source_generation"] = "other"
    elif fault == "duplicate":
        raw = '{"stage":"creating",' + json.dumps(state)[1:]
    else:
        state.update(stage="reindexing", candidate_generation="other")
    result = call(tmp_path, Operation.START, state=raw or state, ok=False)
    assert result["extent"] == 0 and not head.exists() and not backup.exists()


def test_missing_backup_cannot_be_silently_recovered(tmp_path):
    _, state, _, _ = setup(tmp_path)
    head, _, backup = paths(tmp_path, state)
    result = call(tmp_path, Operation.START, state=state)
    before = head.read_bytes()
    backup.unlink()
    call(tmp_path, Operation.RECOVER, ok=False)
    call(tmp_path, Operation.NOTE, result["token"], {**state, "error": "new"}, ok=False)
    assert head.read_bytes() == before


def test_native_record_roundtrips_through_independently_pinned_legacy(tmp_path):
    import sys

    location = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not location:
        pytest.skip("pinned independent legacy checkout not supplied")
    checkout = Path(location)
    assert subprocess.check_output(["git", "-C", str(checkout), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    _, state, before, _ = setup(tmp_path)
    head, mirror, backup = paths(tmp_path, state)
    backup.parent.mkdir()
    backup.write_text(before)
    env = dict(os.environ, PYTHONPATH=str(checkout / "src"))
    subprocess.run(
        [sys.executable, "-c", "import json,sys; from pathlib import Path; from pal.memory.embedding_migration import _save; "
         "_save(Path(sys.argv[1]),json.load(sys.stdin))", str(tmp_path)],
        input=json.dumps(state), text=True, capture_output=True, check=True, cwd=checkout, env=env,
    )
    prior = head.read_bytes()
    receipt = call(tmp_path, Operation.RECOVER)
    assert receipt["token"] == hashlib.sha256(prior).hexdigest() and head.read_bytes() == mirror.read_bytes() == prior
    state["error"] = "从 Native 恢复"
    call(tmp_path, Operation.NOTE, receipt["token"], state)
    result = subprocess.run(
        [sys.executable, "-c", "import json,sys; from pathlib import Path; from pal.memory.embedding_migration import _read_journal; "
         "print(json.dumps(_read_journal(Path(sys.argv[1])),ensure_ascii=False))", str(tmp_path)],
        text=True, capture_output=True, check=True, cwd=checkout, env=env,
    )
    assert json.loads(result.stdout) == state
