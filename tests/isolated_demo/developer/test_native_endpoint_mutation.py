"""Explicit offline endpoint configuration removal and exact durable receipts."""
import json
from contextlib import closing
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys

import pytest

from tests.isolated_demo.developer.test_native_endpoint_inspect import app, seed


def invoke(root, endpoint, *, memcheck=False):
    command = [str(app()), "llm", "delete", endpoint, "--runtime-root", str(root)]
    if memcheck or os.environ.get("PAL_NATIVE_ENDPOINT_MUTATION_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *command]
    result = subprocess.run(command, capture_output=True, text=True,
                            env=dict(os.environ, PYTHONPATH="/not-a-python-runtime"), timeout=30)
    assert result.returncode != 99, result.stderr
    return result


def diagnostic(result):
    lines = [line.removeprefix("pal-native llm: ") for line in result.stderr.splitlines()
             if line.startswith("pal-native llm: ")]
    assert len(lines) == 1, result.stderr
    return json.loads(lines[0])


def dump_state(root):
    with closing(sqlite3.connect(root / "pal.sqlite3")) as db, db:
        return (
            db.execute("SELECT * FROM llm_endpoints ORDER BY endpoint_id").fetchall(),
            db.execute("SELECT * FROM pal_runtime_settings ORDER BY setting_key").fetchall(),
            (root / "secrets.json").read_bytes(),
        )


def setup(root):
    root.mkdir(exist_ok=True)
    seed(root)
    # A synthetic credential-file sentinel: the CLI must never open it.
    (root / "secrets.json").write_bytes(b"private fixture credential store bytes")
    with closing(sqlite3.connect(root / "pal.sqlite3")) as db, db:
        db.executemany("INSERT INTO pal_runtime_settings VALUES (?,?,?)", [
            ("think_level:fixture-z", "high", "fixture"),
            ("think_level:fixture-disabled", "off", "fixture"),
            ("think_level:fixture-茶-model", "high", "fixture"),
            ("unrelated.setting", "preserved", "fixture"),
        ])
        db.execute("UPDATE pal_runtime_settings SET setting_value=' fixture-z ' WHERE setting_key='active_llm_endpoint_id'")


def legacy_delete(root, endpoint):
    path = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not path:
        pytest.skip("pinned independent legacy checkout not supplied")
    legacy = Path(path).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    return subprocess.run(
        [sys.executable, "-m", "pal.main", "llm", "delete", endpoint, "--runtime-root", str(root)],
        cwd=legacy, env=dict(os.environ, PYTHONPATH=str(legacy / "src")),
        capture_output=True, text=True, timeout=15)


@pytest.mark.parametrize("endpoint", [" fixture-z ", "fixture-disabled", "fixture-茶-model"])
def test_native_endpoint_delete_matches_independent_legacy_durable_result(tmp_path, endpoint):
    native = tmp_path / "native"
    portable = tmp_path / "legacy"
    setup(native)
    shutil.copytree(native, portable)
    result = invoke(native, endpoint)
    prior = legacy_delete(portable, endpoint)
    assert result.returncode == prior.returncode == 0, (result.stderr, prior.stderr)
    assert result.stdout == prior.stdout
    assert dump_state(native) == dump_state(portable)
    rows, settings, secret = dump_state(native)
    normalized = endpoint.strip()
    assert all(row[0] != normalized for row in rows)
    assert all(key != f"think_level:{normalized}" for key, _, _ in settings)
    assert any(key == "unrelated.setting" for key, _, _ in settings)
    assert secret == b"private fixture credential store bytes"
    if normalized == "fixture-z":
        assert not any(key == "active_llm_endpoint_id" for key, _, _ in settings)
    else:
        assert any(key == "active_llm_endpoint_id" and value == " fixture-z " for key, value, _ in settings)
    again = invoke(native, endpoint)
    assert again.returncode == 2 and again.stdout == ""
    assert diagnostic(again)["stage"] == "missing"
    assert dump_state(native) == dump_state(portable)


@pytest.mark.parametrize("failure", ["abort_effort", "rollback_effort", "abort_active", "foreign_key", "deferred_commit", "missing", "marker", "held_lease", "schema"])
def test_native_endpoint_delete_refuses_or_rolls_back_exactly(tmp_path, failure):
    from pal.packages.process import runtime_lease

    setup(tmp_path)
    db_path = tmp_path / "pal.sqlite3"
    if failure in {"abort_effort", "rollback_effort", "abort_active"}:
        action = "ROLLBACK" if failure == "rollback_effort" else "ABORT"
        key = "active_llm_endpoint_id" if failure == "abort_active" else "think_level:fixture-z"
        with closing(sqlite3.connect(db_path)) as db, db:
            db.execute(f"""CREATE TRIGGER fixture_refusal BEFORE DELETE ON pal_runtime_settings
                WHEN OLD.setting_key='{key}' BEGIN SELECT RAISE({action}, 'fixture refusal'); END""")
    elif failure in {"foreign_key", "deferred_commit"}:
        with closing(sqlite3.connect(db_path)) as db, db:
            db.execute("PRAGMA foreign_keys=ON")
            deferred = " DEFERRABLE INITIALLY DEFERRED" if failure == "deferred_commit" else ""
            db.execute("CREATE TABLE protected_reference(endpoint_id TEXT REFERENCES llm_endpoints(endpoint_id)" + deferred + ")")
            db.execute("INSERT INTO protected_reference VALUES ('fixture-z')")
    elif failure == "marker":
        (tmp_path / "endpoint-id-migration.json").write_text('{"opaque":"untouched"}')
    elif failure == "schema":
        with closing(sqlite3.connect(db_path)) as db, db:
            db.execute("DROP INDEX llm_endpoints_provider_model_id")
    before = dump_state(tmp_path)
    if failure == "held_lease":
        with runtime_lease(tmp_path):
            result = invoke(tmp_path, "fixture-z")
    else:
        result = invoke(tmp_path, "missing" if failure == "missing" else "fixture-z")
    assert result.returncode == 2 and result.stdout == "", result
    receipt = diagnostic(result)
    assert receipt["extent"] == 0
    assert receipt["stage"] == {
        "abort_effort": "effort", "rollback_effort": "effort", "abort_active": "clear_active",
        "foreign_key": "endpoint", "deferred_commit": "commit", "missing": "missing", "marker": "endpoint_migration",
        "held_lease": "root_lock", "schema": "schema",
    }[failure]
    assert dump_state(tmp_path) == before
    if failure in {"foreign_key", "deferred_commit"}:
        with closing(sqlite3.connect(db_path)) as db:
            assert db.execute("SELECT endpoint_id FROM protected_reference").fetchall() == [("fixture-z",)]
    assert "private fixture credential" not in result.stderr
    if failure == "marker":
        assert (tmp_path / "endpoint-id-migration.json").read_text() == '{"opaque":"untouched"}'
    # All failure paths release the exact legacy runtime lease.
    with runtime_lease(tmp_path):
        pass
