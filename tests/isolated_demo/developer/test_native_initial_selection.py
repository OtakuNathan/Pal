"""Native cold first selection is one actual catalogue transaction."""
from contextlib import closing
import fcntl
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys

import pytest

from tests.isolated_demo.developer.test_native_endpoint_insert import declaration, row
from tests.isolated_demo.developer.test_native_endpoint_inspect import app
from tests.isolated_demo.developer.test_native_endpoint_mutation import diagnostic, dump_state
from tests.isolated_demo.developer.test_native_storage_initialize import invoke as initialize
from tests.isolated_demo.developer.test_native_bundle_deployment import compact_gate, provider, _run
from tests.isolated_demo.developer.test_native_public_launch import public_configuration


def fresh(root):
    root.mkdir(mode=0o700, exist_ok=True)
    result = initialize(root)
    assert result.returncode == 0, result.stderr
    (root / "secrets.json").write_bytes(b"fixture private credential sentinel")


def insert(root, value, *flags):
    path = root / "declaration.json"
    path.write_text(json.dumps(value))
    command = [str(app()), "llm", "add", "--declaration", str(path), "--runtime-root", str(root), "--set-active", *flags]
    if os.environ.get("PAL_NATIVE_INITIAL_SELECTION_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", *command]
    result = subprocess.run(command, capture_output=True, text=True, timeout=30,
                            env=dict(os.environ, PYTHONPATH="/not-a-python-runtime"))
    assert result.returncode != 99, result.stderr
    return result


def test_initial_selection_matches_independent_legacy_durable_state(tmp_path):
    native, legacy_root = tmp_path / "native", tmp_path / "legacy"
    fresh(native)
    shutil.copytree(native, legacy_root)
    value = declaration()
    before = dump_state(native)
    result = insert(native, value)
    assert result.returncode == 0 and "initially selected" in result.stdout, result
    assert row(native) == value
    assert dump_state(native)[2] == before[2]
    assert not (native / "data/security/runtime_state.key").exists()
    assert [(key, value) for key, value, _ in dump_state(native)[1]] == [("active_llm_endpoint_id", "fixture-new")]

    configured = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not configured:
        pytest.skip("pinned independent legacy checkout required")
    legacy = Path(configured).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    prior = subprocess.run([sys.executable, "-c", """
import json, sys
from pathlib import Path
from pal.foundation.persistence import PalV2Database
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
store = PalV2Database(Path(sys.argv[1]))
store.initialize((LLMEndpointModel, PalRuntimeSettingModel))
try:
    with store.transaction():
        endpoint = LLMEndpointRepository().upsert(**json.load(sys.stdin))
        RuntimeSettingRepository().set_active_llm_endpoint_id(endpoint.endpoint_id)
finally:
    store.close()
""", str(legacy_root / "pal.sqlite3")], input=json.dumps(value), text=True, capture_output=True, timeout=15,
                           cwd=legacy, env=dict(os.environ, PYTHONPATH=str(legacy / "src")))
    assert prior.returncode == 0, prior.stderr
    assert row(legacy_root) == row(native)
    assert [(key, value) for key, value, _ in dump_state(legacy_root)[1]] == [(key, value) for key, value, _ in dump_state(native)[1]]
    assert dump_state(legacy_root)[2] == dump_state(native)[2]


@pytest.mark.parametrize("case", ["active", "disabled", "roles", "marker", "role_lock",
                                  "abort", "ignore", "rewrite", "other_setting", "deferred_commit"])
def test_initial_selection_refusal_is_atomic(tmp_path, case):
    fresh(tmp_path)
    value = declaration()
    with closing(sqlite3.connect(tmp_path / "pal.sqlite3")) as db, db:
        if case == "active":
            db.execute("INSERT INTO pal_runtime_settings VALUES ('active_llm_endpoint_id','fixture-old','')")
        elif case == "disabled":
            value["enabled"] = False
        elif case == "roles":
            (tmp_path / "data/bunshin").mkdir(parents=True)
        elif case == "marker":
            (tmp_path / "data").mkdir()
            (tmp_path / "data/.bunshin-archive-cutover.json").write_text("fixture")
        elif case == "deferred_commit":
            db.executescript("DROP TABLE pal_runtime_settings;"
                             "CREATE TABLE fixture_parent(id TEXT PRIMARY KEY);"
                             "CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY, "
                             "setting_value TEXT REFERENCES fixture_parent(id) DEFERRABLE INITIALLY DEFERRED, updated_at TEXT);")
        elif case in ("abort", "ignore", "rewrite", "other_setting"):
            if case == "abort":
                action = "SELECT RAISE(ABORT,'fixture refusal');"
            elif case == "ignore":
                action = "SELECT RAISE(IGNORE);"
            elif case == "rewrite":
                action = "UPDATE pal_runtime_settings SET setting_value='fixture-other' WHERE setting_key='active_llm_endpoint_id';"
            elif case == "other_setting":
                action = "INSERT INTO pal_runtime_settings VALUES ('fixture-other','side effect','');"
            timing = "BEFORE" if case in ("abort", "ignore") else "AFTER"
            db.execute(f"CREATE TRIGGER fixture_active {timing} INSERT ON pal_runtime_settings WHEN NEW.setting_key='active_llm_endpoint_id' BEGIN {action} END")
    before = dump_state(tmp_path)
    if case == "role_lock":
        (tmp_path / "data").mkdir()
        with (tmp_path / "data/.bunshin-lifecycle.lock").open("a+b") as stream:
            fcntl.flock(stream.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
            result = insert(tmp_path, value)
    else:
        result = insert(tmp_path, value)
    assert result.returncode == 2 and not result.stdout, result
    expected = {
        "active": "selection", "disabled": "initial_selection_disabled", "roles": "initial_selection_roles",
        "marker": "initial_selection_roles", "role_lock": "initial_selection_roles", "abort": "selection",
        "ignore": "selection", "rewrite": "verify", "other_setting": "verify", "deferred_commit": "commit",
    }
    assert diagnostic(result)["stage"] == expected[case]
    assert diagnostic(result)["extent"] == 0
    assert dump_state(tmp_path) == before


def test_public_first_selection_and_actual_native_history_refusal(tmp_path, provider):
    root = tmp_path / "runtime"
    root.mkdir(mode=0o700)
    initialized = initialize(root)
    assert initialized.returncode == 0, initialized.stderr
    url, requests = provider
    value = {**declaration(), "base_url": url, "credential_ref": "PAL_SYNTHETIC_HOST_KEY"}
    path = root / "declaration.json"
    path.write_text(json.dumps(value))
    result = public_configuration(app(), "llm", "add", "--declaration", path, "--set-active", "--runtime-root", root)
    assert result.returncode == 0, result.stderr
    first = _run(app(), root, "first question\n/quit\n")
    assert [event["event"] for event in first] == ["ready", "reply", "closed"], first
    assert first[1]["text"] == "answer 1" and first[1]["checkpoint"] == 1
    assert len(requests) == 1
    # A saved checkpoint must not be bypassed by deleting the setting.
    with closing(sqlite3.connect(root / "pal.sqlite3")) as db, db:
        db.execute("DELETE FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'")
    assert not (root / "secrets.json").exists()
    (root / "secrets.json").write_bytes(b"fixture private credential sentinel")
    before = dump_state(root)
    target = {**value, "endpoint_id": "fixture-other", "model_id": "other"}
    result = insert(root, target)
    assert result.returncode == 2, result
    assert diagnostic(result)["stage"] == "initial_selection_history"
    assert dump_state(root) == before
    assert len(requests) == 1


def test_duplicate_initial_selection_flag_refused_by_both_launchers(tmp_path):
    fresh(tmp_path)
    before = dump_state(tmp_path)
    value = declaration()
    result = insert(tmp_path, value, "--set-active")
    assert result.returncode == 2 and dump_state(tmp_path) == before
    result = public_configuration(app(), "llm", "add", "--declaration", tmp_path / "declaration.json",
                                  "--set-active", "--set-active", "--runtime-root", tmp_path)
    assert result.returncode == 2 and "duplicate option" in result.stderr
    assert dump_state(tmp_path) == before
