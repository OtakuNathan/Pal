"""Independent native offline cache policy owner and exact legacy oracle."""
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from tests.isolated_demo.developer.test_native_configuration_cli import _busy
from tests.isolated_demo.developer.test_native_identity_inspect import _native


def _create(root, initial=()):
    root.mkdir(mode=0o700, exist_ok=True)
    database = root / "pal.sqlite3"
    with sqlite3.connect(database) as db:
        db.execute("CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY, setting_value TEXT NOT NULL, updated_at TEXT NOT NULL)")
        db.executemany("INSERT INTO pal_runtime_settings VALUES(?,?, 'fixture')", initial)
    return database


def _run(root, operation, *flags, code=0):
    command = [str(_native()), "core", "cache-reminder", operation, "--runtime-root", str(root), "--json", *flags]
    if os.environ.get("PAL_NATIVE_CACHE_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", *command]
    result = subprocess.run(command, capture_output=True, text=True, timeout=30)
    assert result.returncode == code, (result.stdout, result.stderr)
    if os.environ.get("PAL_NATIVE_CACHE_MEMCHECK") == "1":
        assert "ERROR SUMMARY: 0 errors" in result.stderr
        print(result.stderr)
    return json.loads(result.stdout)


def _values(db):
    with sqlite3.connect(db) as conn:
        return conn.execute("SELECT setting_key, setting_value FROM pal_runtime_settings ORDER BY setting_key").fetchall()


@pytest.mark.parametrize("initial,state", [
    ([], {"mode": "reminder", "enabled": True, "lead_seconds": 300, "min_prefix_tokens": 32768}),
    ([("cache_policy_mode", "keep-alive"), ("cache_warm_deadline_enabled", "  OFF "),
      ("cache_warm_deadline_lead_seconds", " ١_٢٠ "), ("cache_warm_deadline_min_prefix_tokens", str(2**140+17))],
     {"mode": "keep-alive", "enabled": False, "lead_seconds": 120, "min_prefix_tokens": 2**140+17}),
    ([("cache_policy_mode", "unknown"), ("cache_warm_deadline_enabled", "invalid"),
      ("cache_warm_deadline_lead_seconds", "-3"), ("cache_warm_deadline_min_prefix_tokens", "1__2")],
     {"mode": "reminder", "enabled": True, "lead_seconds": 30, "min_prefix_tokens": 32768}),
    ([("cache_warm_deadline_lead_seconds", "\x1e60"), ("cache_warm_deadline_min_prefix_tokens", "9"*4301)],
     {"mode": "reminder", "enabled": True, "lead_seconds": 300, "min_prefix_tokens": 32768}),
])
def test_read_only_projection_preserves_database(tmp_path, initial, state):
    db = _create(tmp_path, initial)
    before = db.read_bytes()
    assert _run(tmp_path, "show") == {"status": "ok", "activation": "on_start", "state": state}
    assert db.read_bytes() == before


def test_patch_atomic_and_opaque_width(tmp_path):
    db = _create(tmp_path, [("unrelated", "keep"), ("cache_warm_deadline_enabled", " YES ")])
    huge = str(2**150 + 17)
    state = _run(tmp_path, "configure", "--no-enabled", "--mode", "keep-alive", "--lead-seconds", "+٠_٤٥",
                 "--min-prefix-tokens", huge)["state"]
    assert state == {"mode": "keep-alive", "enabled": False, "lead_seconds": 45, "min_prefix_tokens": int(huge)}
    assert _run(tmp_path, "show")["state"] == state
    assert dict(_values(db)) == {"unrelated": "keep", "cache_policy_mode": "keep-alive",
                                 "cache_warm_deadline_enabled": "false", "cache_warm_deadline_lead_seconds": "45",
                                 "cache_warm_deadline_min_prefix_tokens": huge}


@pytest.mark.parametrize("case,stage", [
    ("invalid", "input"), ("invalid_number", "input"), ("trigger", "snapshot"),
    ("legacy_lock", "offline_lease"), ("native_lock", "offline_lease"), ("marker", "endpoint_migration"),
])
def test_refusal_does_not_change_settings(tmp_path, case, stage):
    db = _create(tmp_path, [("unrelated", "keep"), ("cache_warm_deadline_enabled", "false")])
    flags = ["--enabled", "--lead-seconds", "45"]
    if case == "invalid":
        flags += ["--min-prefix-tokens", "1023"]
    elif case == "invalid_number":
        flags += ["--min-prefix-tokens", "1_"]
    elif case == "trigger":
        with sqlite3.connect(db) as conn:
            conn.execute("""CREATE TRIGGER refuse_lead BEFORE INSERT ON pal_runtime_settings
                            WHEN NEW.setting_key='cache_warm_deadline_lead_seconds'
                            BEGIN SELECT RAISE(ABORT, 'fixture'); END""")
    elif case == "marker":
        (tmp_path / "endpoint-id-migration.json").write_text("fixture")
    before = db.read_bytes()
    if case.endswith("_lock"):
        with _busy(tmp_path, legacy=case == "legacy_lock"):
            result = _run(tmp_path, "configure", *flags, code=2)
    else:
        result = _run(tmp_path, "configure", *flags, code=2)
    if case.endswith("_lock"):
        assert result["stage"] in {"offline_lease", "private_root", "configuration_directory", "configuration_socket", "connect"}
        assert result.get("outcome") == "not_submitted" or result.get("extent") == 0
    else:
        assert result["stage"] == stage and result["extent"] == 0
    assert db.read_bytes() == before


def test_matches_independent_legacy_cache_cli(tmp_path):
    path = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not path:
        pytest.skip("pinned independent legacy root not supplied")
    legacy = Path(path).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    initial = [("cache_policy_mode", "unknown"), ("cache_warm_deadline_enabled", " YES "),
               ("cache_warm_deadline_lead_seconds", " ١_٢٠ "), ("cache_warm_deadline_min_prefix_tokens", str(2**140+17)),
               ("unrelated", "keep")]
    native_root, legacy_root = tmp_path / "native", tmp_path / "legacy"
    native_db, legacy_db = _create(native_root, initial), _create(legacy_root, initial)
    env = dict(os.environ, PYTHONPATH=str(legacy / "src"))

    def oracle(operation, *flags):
        output = subprocess.run([sys.executable, "-m", "pal.main", "core", "cache-reminder", operation,
                                 "--runtime-root", str(legacy_root), "--json", *flags],
                                cwd=legacy, env=env, capture_output=True, text=True, timeout=20)
        assert output.returncode == 0, (output.stdout, output.stderr)
        return json.loads(output.stdout)

    for operation, flags in [
        ("show", ()),
        ("configure", ("--mode", "keep-alive", "--no-enabled", "--lead-seconds", "45")),
        ("configure", ("--enabled", "--min-prefix-tokens", str(2**140+19))),
        ("configure", ("--lead-seconds", "١_٠٠")),
        ("show", ()),
    ]:
        assert _run(native_root, operation, *flags) == oracle(operation, *flags)
        assert _values(native_db) == _values(legacy_db)
