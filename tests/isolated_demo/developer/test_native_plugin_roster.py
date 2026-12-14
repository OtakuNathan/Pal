"""Read-only native plugin declaration inventory; no entrypoint is imported."""
from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from tests.isolated_demo.developer.test_native_plugin_configuration import seed
from tests.isolated_demo.developer.test_native_endpoint_inspect import app


def observe(root):
    cmd = [str(app()), "check-plugin-roster", "--runtime-root", str(root)]
    if os.environ.get("PAL_NATIVE_PLUGIN_CONFIG_MEMCHECK") == "1":
        cmd = ["valgrind", "--error-exitcode=99", "--leak-check=full",
               "--errors-for-leak-kinds=definite,indirect,possible", *cmd]
    result = subprocess.run(cmd, capture_output=True, text=True, timeout=30,
                            env=dict(os.environ, PYTHONPATH="/not-a-python-runtime"))
    assert result.returncode != 99, result.stderr
    return result


def manifest(root, name, *, source="_builtin", enabled=True, dependencies=(), extra=""):
    directory = root / "plugins" / source / name
    directory.mkdir(parents=True)
    path = directory / "plugin.toml"
    path.write_text(f'plugin_id = "{name}"\nentrypoint = "private_fixture.never_import"\n'
                    f'version = "1"\nlifecycle_protocol = "raii.v1"\n'
                    f'enabled_by_default = {str(enabled).lower()}\n'
                    f'requires_plugins = {json.dumps(list(dependencies))}\n'
                    'requires_ports = ["fixture:port"]\n' + extra)
    return path


def preference(db, key, value):
    db.execute("INSERT INTO pal_runtime_settings VALUES (?,?,?)", (key, json.dumps(value), ""))


def test_native_roster_matches_pinned_legacy_manifest_reader(tmp_path):
    path = seed(tmp_path)
    manifest(tmp_path, "fixture-a", extra='[channel]\nendpoint_types=["fixture-channel"]\n')
    manifest(tmp_path, "fixture-b", enabled=False, dependencies=("fixture-a", "missing"))
    manifest(tmp_path, "fixture-c", source="community", dependencies=("fixture-a",))
    manifest(tmp_path, "fixture-d", source="community", enabled=False)
    manifest(tmp_path, "fixture-e", source="community")
    records = tmp_path / "packages/records"
    records.mkdir(parents=True)
    (records / "plugin-fixture-e.json").write_text('{"status":"cleanup_failed","private":"not_output"}')
    with closing(sqlite3.connect(path)) as db, db:
        preference(db, "plugin.enabled:fixture-a", False)
        preference(db, "plugin.enabled:fixture-b", True)
        preference(db, "plugin.retained:fixture-d", {"enabled": True, "config": {"private": "not_output"}})
        db.execute("INSERT INTO plugin_bundles VALUES (?,?,?,?,?,?,?,?,?,?,?)",
                   ("fixture-c", "never_imported", "1", "private_fixture_path", 0, 1, "{}", "attached", None, "", ""))
    before = path.read_bytes()
    result = observe(tmp_path)
    assert result.returncode == 0, result.stderr
    report = json.loads(result.stdout)
    assert "private_fixture" not in result.stdout and "not_output" not in result.stdout
    assert path.read_bytes() == before
    rows = report["rows"]
    assert [(r["id"], r["enabled"], r["enabled_source"], r["removal_pending"]) for r in rows] == [
        ("fixture-a", False, 1, False), ("fixture-b", True, 1, False),
        ("fixture-c", False, 2, False), ("fixture-d", True, 3, False), ("fixture-e", True, 0, True)]
    assert report["missing"] == [{"plugin": "fixture-b", "dependency": "missing"}]
    configured = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not configured:
        pytest.skip("pinned independent legacy checkout required")
    legacy = Path(configured).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    prior = subprocess.run([sys.executable, "-c", """
import json, sys
from pathlib import Path
from types import SimpleNamespace
from pal.plugins.host import PluginHost
root = Path(sys.argv[1])
host = SimpleNamespace(context=SimpleNamespace(module_registry={}), module_to_plugin={}, manifests={})
rows = []
for source in ("_builtin", "community"):
    for path in sorted((root / "plugins" / source).glob("*/plugin.toml")):
        m = PluginHost._read_manifest(host, path)
        rows.append({"id": m.plugin_id, "module": m.module_id, "version": m.version,
                     "requires_plugins": list(m.requires_plugins), "requires_ports": list(m.requires_ports),
                     "channel_types": list(m.channel_endpoint_types)})
        if m.plugin_id != "fixture-e":
            host.manifests[m.plugin_id] = m
print(json.dumps({"rows": sorted(rows, key=lambda x: x["id"]), "order": PluginHost._topological_order(host)}))
""", str(tmp_path)], cwd=legacy, capture_output=True, text=True, timeout=20,
                           env=dict(os.environ, PYTHONPATH=str(legacy / "src")))
    assert prior.returncode == 0, prior.stderr
    old = json.loads(prior.stdout)
    assert [{k:r[k] for k in old["rows"][0]} for r in rows] == old["rows"]
    assert report["dependency_order"] == old["order"]


@pytest.mark.parametrize("case", ["syntax", "cycle", "duplicate", "symlink", "bad_enabled", "retained_duplicate", "bad_removal"])
def test_invalid_roster_is_not_empty_success(tmp_path, case):
    path = seed(tmp_path)
    if case == "syntax":
        manifest(tmp_path, "fixture").write_text("[invalid")
    elif case == "cycle":
        manifest(tmp_path, "fixture-a", dependencies=("fixture-b",))
        manifest(tmp_path, "fixture-b", dependencies=("fixture-a",))
    elif case == "duplicate":
        manifest(tmp_path, "fixture")
        manifest(tmp_path, "fixture", source="community")
    elif case == "symlink":
        m = manifest(tmp_path, "fixture")
        backup = m.with_name("backup")
        m.rename(backup)
        m.symlink_to(backup)
    elif case == "bad_enabled":
        m = manifest(tmp_path, "fixture")
        m.write_text(m.read_text().replace("enabled_by_default = true", "enabled_by_default = 1"))
    elif case == "retained_duplicate":
        manifest(tmp_path, "fixture", source="community")
        with closing(sqlite3.connect(path)) as db, db:
            db.execute("INSERT INTO pal_runtime_settings VALUES (?,?,?)",
                       ("plugin.retained:fixture", '{"enabled":true,"enabled":false}', ""))
    else:
        manifest(tmp_path, "fixture", source="community")
        records = tmp_path / "packages/records"
        records.mkdir(parents=True)
        (records / "plugin-fixture.json").write_text('{"status":"cleanup_failed","status":"installed"}')
    before = path.read_bytes()
    result = observe(tmp_path)
    assert result.returncode == 2 and not result.stdout, result
    assert "plugin roster" in result.stderr and path.read_bytes() == before


def test_empty_native_roster(tmp_path):
    seed(tmp_path)
    result = observe(tmp_path)
    assert result.returncode == 0, result.stderr
    assert json.loads(result.stdout) == {"status": "observed", "rows": [], "dependency_order": [],
                                         "missing": [], "persisted_without_manifest": []}
    assert not (tmp_path / "plugins").exists()


def test_repository_builtin_manifest_inventory(tmp_path):
    seed(tmp_path)
    import tomllib

    source = Path(__file__).resolve().parents[3] / "python/pal/plugins_builtin"
    expected = {}
    for path in sorted(source.glob("*/plugin.toml")):
        facts = tomllib.loads(path.read_text())
        destination = tmp_path / "plugins/_builtin" / path.parent.name / "plugin.toml"
        destination.parent.mkdir(parents=True)
        destination.write_bytes(path.read_bytes())
        expected[facts["plugin_id"]] = facts
    assert expected
    result = observe(tmp_path)
    assert result.returncode == 0, result.stderr
    report = json.loads(result.stdout)
    assert set(expected) == {row["id"] for row in report["rows"]}
    positions = {name: i for i, name in enumerate(report["dependency_order"])}
    for row in report["rows"]:
        facts = expected[row["id"]]
        assert row["enabled"] == facts.get("enabled_by_default", True)
        assert row["module"] == facts.get("module_id", facts["plugin_id"])
        for dep in row["requires_plugins"]:
            if dep in positions:
                assert positions[dep] < positions[row["id"]]
