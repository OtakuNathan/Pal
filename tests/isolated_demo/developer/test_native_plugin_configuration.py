"""Actual native cold plugin preferences: persisted configuration only."""
from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from tests.isolated_demo.developer.test_native_endpoint_inspect import app
from tests.isolated_demo.developer.test_native_storage_initialize import invoke as initialize


def inspect(root):
    command = [str(app()), "check-plugin-configuration", "--runtime-root", str(root)]
    if os.environ.get("PAL_NATIVE_PLUGIN_CONFIG_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                   "--errors-for-leak-kinds=definite,indirect,possible", *command]
    result = subprocess.run(command, capture_output=True, text=True, timeout=30,
                            env=dict(os.environ, PYTHONPATH="/not-a-python-runtime"))
    assert result.returncode != 99, result.stderr
    return result


def seed(root):
    root.mkdir(mode=0o700, exist_ok=True)
    result = initialize(root)
    assert result.returncode == 0, result.stderr
    return root / "pal.sqlite3"


def test_actual_native_storage_and_pinned_legacy_plugin_preferences(tmp_path):
    native = tmp_path / "native"
    path = seed(native)
    expected_empty = {"status": "observed", "bundle_table_present": True, "preferences": [], "bundles": []}
    result = inspect(native)
    assert result.returncode == 0 and json.loads(result.stdout) == expected_empty
    with closing(sqlite3.connect(path)) as db:
        assert db.execute("SELECT count(*) FROM plugin_bundles").fetchone() == (0,)
    configured = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not configured:
        pytest.skip("pinned independent legacy checkout required")
    legacy = Path(configured).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    prior = subprocess.run([sys.executable, "-c", """
import json, sys
from pathlib import Path
from pal.foundation.persistence import PalV2Database
from pal.plugins.models import PluginBundleModel
from pal.plugins.repository import PluginBundleRepository
from pal.plugins.settings import PluginSettings
from pal.llm.models import PalRuntimeSettingModel
root = Path(sys.argv[1])
store = PalV2Database(root / "pal.sqlite3")
store.initialize((PluginBundleModel, PalRuntimeSettingModel))
try:
    repo = PluginBundleRepository()
    for name, enabled, version in (("fixture-a", True, "1"), ("fixture-茶", False, "2")):
        repo.upsert_discovered(plugin_id=name, entrypoint="fixture:never_loaded", version=version,
                               filesystem_path="/fixture/private-path", enabled_by_default=enabled)
        repo.set_attached(name, True)
        repo.set_config(name, {"private": "private fixture configuration"})
    bundles = [{"id": row.plugin_id, "version": row.version, "enabled": bool(row.enabled)} for row in repo.list_all()]
finally:
    store.close()
settings = PluginSettings(root)
ids = ["fixture-a", "fixture-b", "fixture-default"]
for name, value in zip(ids, [False, True, None]):
    settings.set("plugin.enabled:" + name, value)
settings.set("different.setting", {"private": "unrelated fixture value"})
print(json.dumps({"status": "observed", "bundle_table_present": True,
                  "preferences": [{"id": name, "enabled": settings.get("plugin.enabled:" + name)} for name in ids],
                  "bundles": bundles}, ensure_ascii=False))
""", str(native)], cwd=legacy, capture_output=True, text=True, timeout=15,
                           env=dict(os.environ, PYTHONPATH=str(legacy / "src")))
    assert prior.returncode == 0, prior.stderr
    before = path.read_bytes()
    result = inspect(native)
    assert result.returncode == 0 and json.loads(result.stdout) == json.loads(prior.stdout), result
    assert "private" not in result.stdout and "attached" not in result.stdout and "entrypoint" not in result.stdout
    assert path.read_bytes() == before


def test_older_partial_storage_distinguishes_absent_bundle_table(tmp_path):
    path = tmp_path / "pal.sqlite3"
    with closing(sqlite3.connect(path)) as db, db:
        db.execute("CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY, setting_value TEXT, updated_at TEXT)")
        db.execute("INSERT INTO pal_runtime_settings VALUES (?,?,?)", ("plugin.enabled:fixture", " \ntrue\t ", ""))
    before = path.read_bytes()
    result = inspect(tmp_path)
    assert result.returncode == 0, result.stderr
    assert json.loads(result.stdout) == {"status": "observed", "bundle_table_present": False,
                                         "preferences": [{"id": "fixture", "enabled": True}], "bundles": []}
    assert path.read_bytes() == before


@pytest.mark.parametrize("case", ["bad_bool", "null_id", "duplicate", "invalid_utf8", "bundle_bool", "missing_column", "view", "missing_settings"])
def test_malformed_persisted_roster_never_becomes_empty_success(tmp_path, case):
    path = seed(tmp_path)
    with closing(sqlite3.connect(path)) as db, db:
        if case in ("bad_bool", "null_id", "invalid_utf8"):
            if case == "bad_bool":
                db.execute("INSERT INTO pal_runtime_settings VALUES (?,?,?)", ("plugin.enabled:fixture", "1", ""))
            elif case == "null_id":
                db.execute("INSERT INTO pal_runtime_settings VALUES (?,?,?)", ("plugin.enabled:", "true", ""))
            else:
                db.execute("INSERT INTO pal_runtime_settings VALUES (CAST(? AS TEXT),'true','')", (b"plugin.enabled:\xff",))
        elif case == "duplicate":
            db.execute("DROP TABLE pal_runtime_settings")
            db.execute("CREATE TABLE pal_runtime_settings(setting_key TEXT,setting_value TEXT)")
            db.executemany("INSERT INTO pal_runtime_settings VALUES (?,?)", [("plugin.enabled:fixture", "true"), ("plugin.enabled:fixture", "false")])
        elif case == "bundle_bool":
            db.execute("INSERT INTO plugin_bundles VALUES (?,?,?,?,?,?,?,?,?,?,?)",
                       ("fixture", "not-loaded", "1", "/fictional", 2, 0, "{}", "discovered", None, "", ""))
        elif case == "missing_column":
            db.execute("DROP TABLE plugin_bundles")
            db.execute("CREATE TABLE plugin_bundles(plugin_id TEXT, enabled INTEGER)")
        elif case == "view":
            db.execute("DROP TABLE plugin_bundles")
            db.execute("CREATE VIEW plugin_bundles AS SELECT 'fixture' AS plugin_id,'1' AS version,1 AS enabled")
        elif case == "missing_settings":
            db.execute("DROP TABLE pal_runtime_settings")
    before = path.read_bytes()
    result = inspect(tmp_path)
    assert result.returncode == 2 and not result.stdout, result
    assert "plugin configuration" in result.stderr and path.read_bytes() == before


def test_missing_or_symlinked_database_is_not_provisioned(tmp_path):
    root = tmp_path / "root"
    root.mkdir()
    result = inspect(root)
    assert result.returncode == 2 and not list(root.iterdir())
    target = seed(tmp_path / "target")
    before = target.read_bytes()
    link = root / "pal.sqlite3"
    link.symlink_to(target)
    result = inspect(root)
    assert result.returncode == 2 and link.is_symlink() and target.read_bytes() == before
