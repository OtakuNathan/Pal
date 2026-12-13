"""Independent Native coordinator recovery, with no Python provider ever invoked."""
from __future__ import annotations

from contextlib import closing
import json
import os
from pathlib import Path
import subprocess

import pytest

from pal.memory.native_embedding_journal import Operation
from tests.isolated_demo.developer.test_native_embedding_journal import (
    PROFILE, VERIFY, call, paths, setup, sha,
)


def driver(root, *extra, ok=True):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("standalone Native build not supplied")
    binary = Path(build) / "native_embedding_resume_driver"
    assert binary.is_file()
    args = [str(binary), str(root), *map(str, extra)]
    if os.environ.get("PAL_NATIVE_RESUME_MEMCHECK"):
        args = ["valgrind", "--leak-check=full", "--show-leak-kinds=all",
                "--errors-for-leak-kinds=definite,indirect,possible", "--error-exitcode=99", *args]
    result = subprocess.run(args, text=True, capture_output=True, timeout=30)
    assert result.returncode == (0 if ok else 1), (result.stdout, result.stderr)
    value = json.loads(result.stdout)
    if value["record"]:
        value["record"] = json.loads(value["record"])
    return value


def seed(root, *, publish=True, configuring=False):
    storage, state, before, target = setup(root)
    token = call(root, Operation.START, state=state)["token"]
    with closing(storage.open(read_only=True)) as original:
        repo = storage.candidate(original)
    try:
        state.update(stage="preparing_indexes", candidate_generation=repo.generation_id)
        token = call(root, Operation.CANDIDATE, token, state)["token"]
        state["stage"] = "reindexing"
        token = call(root, Operation.REBUILD, token, state)["token"]
        state.update(stage="publishing", verification=VERIFY)
        token = call(root, Operation.VERIFY, token, state)["token"]
        if publish:
            repo.database.execute_sql("INSERT OR REPLACE INTO memory_embedding_space VALUES(1,?,NULL)", (json.dumps(PROFILE),))
            storage.publish_reindexed(repo, source_generation=state["source_generation"], profile=PROFILE)
        if configuring:
            state["stage"] = "configuring"
            call(root, Operation.PUBLISHED, token, state)
    finally:
        repo.close()
    return storage, state, before, target


@pytest.mark.parametrize("already_configured", [False, True])
def test_published_candidate_recovers_without_provider(tmp_path, already_configured):
    storage, state, before, target = seed(tmp_path, configuring=already_configured)
    config = tmp_path / "config.toml"
    if already_configured:
        config.write_text(target)
    inode = config.stat().st_ino
    result = driver(tmp_path)
    assert result["stage"] == 0 and result["record"]["stage"] == "completed"
    assert result["journal"] == 1 and result["effects"][5:] == [0, 1, 0]
    assert result["record"]["config_after_digest"] == sha(target)
    assert storage.current() == state["candidate_generation"]
    assert config.read_text() == target
    if already_configured:
        assert config.stat().st_ino == inode
    head, mirror, backup = paths(tmp_path, state)
    assert mirror.read_bytes() == head.read_bytes() and backup.read_text() == before
    unchanged = head.read_bytes()
    repeated = driver(tmp_path)
    assert repeated["record"] == result["record"] and head.read_bytes() == unchanged
    assert repeated["journal"] == 0 and repeated["effects"] == [0] * 8


def test_manual_config_edit_refuses_without_republishing(tmp_path):
    storage, state, before, _ = seed(tmp_path)
    config = tmp_path / "config.toml"
    config.write_text(before + "# changed\n")
    value = driver(tmp_path, ok=False)
    assert "configuration changed" in value["error"]
    assert storage.current() == state["candidate_generation"]
    assert value["record"]["stage"] == "publishing"
    assert config.read_text() == before + "# changed\n"


def test_unpublished_generation_cannot_skip_provider(tmp_path):
    storage, state, before, _ = seed(tmp_path, publish=False)
    value = driver(tmp_path, ok=False)
    assert "provider invocation" in value["error"]
    assert value["record"]["stage"] == "publishing"
    assert storage.current() == state["source_generation"]
    assert (tmp_path / "config.toml").read_text() == before


def test_native_resume_owns_snapshot_before_provider_binding(tmp_path):
    storage, state, before, _ = setup(tmp_path)
    call(tmp_path, Operation.START, state=state)
    result = driver(tmp_path, ok=False)
    assert "provider invocation" in result["error"]
    assert result["effects"][2:4] == [1, 1]
    saved = result["record"]
    assert saved["stage"] == "preparing_indexes" and saved["candidate_generation"]
    assert saved["candidate_generation"] != state["source_generation"]
    assert storage.current() == state["source_generation"]
    assert storage.path(saved["candidate_generation"]).is_file()
    assert (tmp_path / "config.toml").read_text() == before
    again = driver(tmp_path, ok=False)["record"]
    assert again["candidate_generation"] == saved["candidate_generation"]


def test_native_migrate_owns_declaration_and_candidate(tmp_path):
    storage, state, before, target = setup(tmp_path)
    patch_file = tmp_path / "patch.json"
    patch_file.write_text(json.dumps(state["patch"]))
    result = driver(tmp_path, "--migrate", patch_file, ok=False)
    observed = result["record"]
    assert result["stage"] == 6 and "provider invocation" in result["error"]
    assert observed["stage"] == "preparing_indexes" and len(observed["run_id"]) == 32
    assert observed["source_generation"] == storage.current() == state["source_generation"]
    assert observed["config_before_digest"] == sha(before) and observed["config_target_digest"] == sha(target)
    assert observed["target_identity"] == PROFILE
    assert result["effects"][2:4] == [1, 1] and result["effects"][-1] == 1
    head, mirror, backup = paths(tmp_path, observed)
    assert head.read_bytes() == mirror.read_bytes() and backup.read_text() == before
    token = head.read_bytes()
    # A second migrate cannot replace an incomplete run.
    refused = driver(tmp_path, "--migrate", patch_file, ok=False)
    assert "incomplete" in refused["error"] and refused["effects"][-1] == 0
    assert head.read_bytes() == token


@pytest.mark.parametrize("raw", ['{}', '{"model_name":null}', '{"model_name":"a","model_name":"b"}', '{"other":"x"}',
                                 '{"local_base_url":"http://user:private@example.invalid"}',
                                 '{"remote_base_urls":["file:///tmp/fixture"]}',
                                 '{"local_base_url":"http://example.invalid/path with space"}'])
def test_native_migrate_refuses_invalid_patch_before_declaration(tmp_path, raw):
    storage, state, _, _ = setup(tmp_path)
    patch_file = tmp_path / "patch.json"
    patch_file.write_text(raw)
    result = driver(tmp_path, "--migrate", patch_file, ok=False)
    assert result["stage"] == 1 and result["effects"] == [0] * 8
    assert not paths(tmp_path, state)[0].exists() and storage.current() == state["source_generation"]


def test_native_migrate_refuses_symlink_patch(tmp_path):
    _, state, _, _ = setup(tmp_path)
    patch_file = tmp_path / "patch.json"
    source = tmp_path / "source.json"
    source.write_text(json.dumps(state["patch"]))
    patch_file.symlink_to(source)
    result = driver(tmp_path, "--migrate", patch_file, ok=False)
    assert result["stage"] == 1 and not paths(tmp_path, state)[0].exists()


def test_native_upgrade_no_work_without_opening_provider(tmp_path):
    storage, state, before, _ = setup(tmp_path)
    result = driver(tmp_path, "--upgrade", tmp_path / "unused-legacy.sqlite3")
    assert result["stage"] == 12 and not result["record"] and result["effects"] == [0] * 8
    assert storage.current() == state["source_generation"] and (tmp_path / "config.toml").read_text() == before
    assert not paths(tmp_path, state)[0].exists()


def test_native_upgrade_detects_unidentified_generation(tmp_path):
    storage, state, before, _ = setup(tmp_path)
    with closing(storage.open()) as repo:
        repo.Fact.create(fact_id="legacy", summary="old", search_text="old")
        repo.Embedding.create(embedding_id="fact:legacy:primary", document_id="fact:legacy", embedding_kind="primary",
                              model_name="old", index_status="ready", source_text_hash="old")
    result = driver(tmp_path, "--upgrade", tmp_path / "unused-legacy.sqlite3", ok=False)
    observed = result["record"]
    assert result["stage"] == 6 and observed["stage"] == "preparing_indexes"
    assert observed["patch"] == {} and observed["config_before_digest"] == observed["config_target_digest"] == sha(before)
    assert result["effects"][-1] == 1 and storage.current() == state["source_generation"]


def test_native_resume_refuses_changed_durable_patch_before_candidate_or_provider(tmp_path):
    storage, state, before, _ = setup(tmp_path)
    call(tmp_path, Operation.START, state=state)
    head, mirror, _ = paths(tmp_path, state)
    state["patch"] = {"model_name": "changed"}
    # Simulated independently tampered transport-neutral durable declaration.
    head.write_text(json.dumps(state))
    mirror.write_bytes(head.read_bytes())
    result = driver(tmp_path, ok=False)
    assert result["stage"] == 4 and "target digest" in result["error"]
    assert result["record"]["stage"] == "creating" and result["record"]["candidate_generation"] is None
    assert result["effects"][2:4] == [0, 0] and storage.current() == state["source_generation"]
    assert (tmp_path / "config.toml").read_text() == before
