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


def driver(root, *, ok=True):
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("standalone Native build not supplied")
    binary = Path(build) / "native_embedding_resume_driver"
    assert binary.is_file()
    args = [str(binary), str(root)]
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
    assert result["journal"] == 1 and result["effects"][5:] == [0, 1]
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
    assert repeated["journal"] == 0 and repeated["effects"] == [0] * 7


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
