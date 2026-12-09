"""Private resident composition from actual installed declarations only."""
from __future__ import annotations

import fcntl
import json
from pathlib import Path
import sqlite3
import subprocess

import pytest

from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
from tests.isolated_demo.developer.test_native_python_channel import _installed_language_args, _edge_environment


@pytest.mark.parametrize("mode,stage", [
    ("missing-memory", "review_provider_binding"),
    ("disabled-memory", "review_provider_binding"),
    ("malformed", "installed_language_registry"),
    ("dependency", "installed_language_registry"),
    ("duplicate", "installed_language_registry"),
    ("locked", "installed_language_root_lock"),
    ("migration", "endpoint_migration"),
])
def test_installed_language_refuses_unadmitted_native_graph(tmp_path, provider, mode, stage):
    root = tmp_path / "runtime"
    url, seen = provider
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        connection.execute("DELETE FROM channel_endpoints")
        connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0, "{}", "{}", "created", "original", None))
    # Real committed generation without a native physical declaration is
    # not silently treated as a text-only composition.
    if mode in ("missing-memory", "disabled-memory"):
        _legacy(root, """
import json,sys
from pathlib import Path
from pal.memory.storage import MemoryStorage
MemoryStorage(Path(sys.argv[1])).create_initial()
print(json.dumps({"created":True}))
""", {})
    if mode in ("disabled-memory", "malformed", "dependency", "duplicate"):
        manifest = root / "plugins/_builtin/sqlite_vec_l3/plugin.toml"
        manifest.parent.mkdir(parents=True)
        checkout = Path(__file__).resolve().parents[3]
        source = (checkout / "src/pal/plugins_builtin/sqlite_vec_l3/plugin.toml").read_text()
        # If a rejected declaration is erroneously imported, it cannot
        # accidentally mount some other language provider.
        source = source.replace("pal.plugins.l3.native_review_facade", "not_an_importable_native_memory")
        if mode == "disabled-memory":
            with sqlite3.connect(db) as connection:
                connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
                                   ("plugin.enabled:sqlite_vec_l3", "false", "fixture"))
        if mode == "malformed":
            source = source.replace('provider = "sqlite_vec_l3"', 'provider = "different"')
        if mode == "dependency":
            source = source.replace('requires_ports = ["memory:memory"]', 'requires_ports = ["different:unbound"]')
        manifest.write_text(source)
        if mode == "duplicate":
            other = root / "plugins/community/other/plugin.toml"
            other.parent.mkdir(parents=True)
            other.write_text(source.replace('plugin_id = "sqlite_vec_l3"', 'plugin_id = "other"'))
    if mode == "migration":
        (root / "endpoint-id-migration.json").write_text("{}")
    (root / "packages").mkdir(exist_ok=True)
    with (root / "packages/.runtime.lock").open("a") as guard:
        if mode == "locked":
            fcntl.flock(guard, fcntl.LOCK_EX | fcntl.LOCK_NB)
        result = subprocess.run(_installed_language_args(_build(), root), capture_output=True, text=True,
                                env=_edge_environment(), timeout=30)
        if mode == "locked":
            fcntl.flock(guard, fcntl.LOCK_UN)
        # Exact root/package ownership is released even on early refusal.
        fcntl.flock(guard, fcntl.LOCK_EX | fcntl.LOCK_NB)
    records = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 1 and not seen, (records, result.stderr)
    assert records[0]["stage"] == stage, records
    assert not any(record["event"] == "ready" for record in records)
    assert "No module named" not in result.stderr and not (root / "pal.sock").exists()
