"""Native persisted identity inspection is typed, read-only and lossless."""
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest


def _native():
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not build:
        pytest.skip("native model build not supplied")
    app = Path(build) / "pal-native"
    if not app.is_file() or not (Path(build) / "native_dialogue_driver").is_file():
        pytest.skip("independent native resident bootstrap not built")
    return app


def _run(app, root):
    command = [str(app), "identity", "show", "--runtime-root", str(root), "--json"]
    if os.environ.get("PAL_NATIVE_IDENTITY_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", *command]
    result = subprocess.run(command, capture_output=True, text=True, timeout=30)
    assert result.returncode != 99, result.stderr
    return result


def _create(db):
    with sqlite3.connect(db) as connection:
        connection.executescript("""
            CREATE TABLE pal_personas(persona_id TEXT PRIMARY KEY,display_name TEXT NOT NULL,language TEXT NOT NULL,
                vibe TEXT,tone TEXT,core_policy TEXT NOT NULL,created_at TEXT NOT NULL,updated_at TEXT NOT NULL);
            CREATE TABLE user_preferences(preference_id TEXT PRIMARY KEY,style_preference TEXT,timezone TEXT,
                preferences_blob TEXT NOT NULL,created_at TEXT NOT NULL,updated_at TEXT NOT NULL);
        """)


def _seed(db):
    with sqlite3.connect(db) as connection:
        connection.execute(
            "INSERT INTO pal_personas VALUES(?,?,?,?,?,?,?,?)",
            ("default", "Pal 中文", "zh", None, "warm", '["Verify facts.", "保持诚实"]',
             "2026-12-01 01:00:00", "2026-12-01 01:00:00"),
        )
        connection.execute(
            "INSERT INTO user_preferences VALUES(?,?,?,?,?,?)",
            ("default", "concise", "UTC",
             '{"wide":123456789012345678901234567890,"nested":[true,null,{"name":"茶","n":-123456789012345678901234567890}]}',
             "2026-12-01 01:00:00", "2026-12-01 01:00:00"),
        )


def _fingerprint(db):
    return hashlib.sha256(db.read_bytes()).digest()


@pytest.mark.parametrize("compare_legacy", [False, True])
def test_native_identity_persisted_inspection(tmp_path, compare_legacy):
    app = _native()
    db = tmp_path / "pal.sqlite3"
    _create(db)
    _seed(db)
    before = _fingerprint(db)
    db.chmod(0o400)
    first = _run(app, tmp_path)
    db.chmod(0o600)
    assert first.returncode == 0, first.stderr
    data = json.loads(first.stdout)
    assert data["status"] == "ok" and data["source"] == "persisted" and data["activation"] == "not_requested"
    assert data["state"]["persona"]["display_name"] == "Pal 中文"
    assert data["state"]["preferences"]["preferences_blob"]["wide"] == 123456789012345678901234567890
    assert _fingerprint(db) == before
    if not compare_legacy:
        return
    legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not legacy:
        pytest.skip("independent legacy oracle root not supplied")
    legacy = Path(legacy).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    env = dict(os.environ, PYTHONPATH=str(legacy / "src"))
    prior = subprocess.run(
        [sys.executable, "-m", "pal.main", "identity", "show", "--runtime-root", str(tmp_path), "--json"],
        cwd=legacy, env=env, capture_output=True, text=True, timeout=15,
    )
    assert prior.returncode == 0, prior.stderr
    assert data["state"] == json.loads(prior.stdout)["state"]
    assert _fingerprint(db) == before


@pytest.mark.parametrize("case", ["missing_database", "missing_schema", "empty", "malformed_profile", "invalid_utf8"])
def test_native_identity_persisted_inspection_refuses_without_writes(case, tmp_path):
    app = _native()
    db = tmp_path / "pal.sqlite3"
    if case == "missing_schema":
        with sqlite3.connect(db) as connection:
            connection.execute("CREATE TABLE unrelated(id INTEGER)")
    elif case != "missing_database":
        _create(db)
        if case != "empty":
            _seed(db)
            with sqlite3.connect(db) as connection:
                if case == "invalid_utf8":
                    connection.execute("UPDATE pal_personas SET display_name=CAST(X'FF' AS TEXT)")
                else:
                    connection.execute("UPDATE user_preferences SET preferences_blob='not JSON'")
    before = _fingerprint(db) if db.exists() else None
    result = _run(app, tmp_path)
    payload = json.loads(result.stdout)
    if case == "empty":
        assert result.returncode == 0
        assert payload["state"] == {"has_persona": False, "has_preferences": False, "persona": None, "preferences": None}
    else:
        assert result.returncode == 2
        assert payload["status"] == "error" and "state" not in payload
        assert payload["source"] == "persisted"
        assert payload["extent"] == 0
    assert (_fingerprint(db) if db.exists() else None) == before
