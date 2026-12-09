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


@pytest.mark.parametrize("mode,stage", [
    ("no-declarations", None),
    ("disabled-memory", None),
    ("disabled-channel", None),
    ("enabled-memory", "installed_language_unavailable"),
    ("enabled-channel", "installed_language_unavailable"),
    ("missing-committed-memory", "review_provider_binding"),
    ("malformed", "installed_language_registry"),
])
def test_native_installed_composition_without_language_image(tmp_path, provider, mode, stage):
    import select
    import socket

    from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync

    root = tmp_path / "runtime"
    url, seen = provider
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        connection.execute("DELETE FROM channel_endpoints")
        connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                            "{}", "{}", "created", "original", None))
    checkout = Path(__file__).resolve().parents[3]
    if mode in {"disabled-memory", "enabled-memory", "malformed"}:
        source = (checkout / "src/pal/plugins_builtin/sqlite_vec_l3/plugin.toml").read_text()
        manifest = root / "plugins/_builtin/sqlite_vec_l3/plugin.toml"
        manifest.parent.mkdir(parents=True)
        if mode == "malformed":
            source = source.replace('provider = "sqlite_vec_l3"', 'provider = "wrong"')
        if mode == "disabled-memory":
            with sqlite3.connect(db) as connection:
                connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
                                   ("plugin.enabled:sqlite_vec_l3", "false", "fixture"))
        manifest.write_text(source)
    if mode in {"enabled-channel", "disabled-channel"}:
        source = (checkout / "providers/telegram/provider.toml").read_text()
        manifest = root / "channel/providers/telegram/provider.toml"
        manifest.parent.mkdir(parents=True)
        if mode == "disabled-channel":
            source = source.replace("enabled = true", "enabled = false")
        manifest.write_text(source)
    if mode == "missing-committed-memory":
        _legacy(root, """
from pathlib import Path
import sys
from pal.memory.storage import MemoryStorage
MemoryStorage(Path(sys.argv[1])).create_initial()
print('{}')
""", {})

    executable = _build() / "native_resident_bootstrap_driver"
    assert executable.is_file()
    args = [str(executable), "dialogue-installed-native", "--runtime-root", str(root)]
    env = _edge_environment()
    env["PYTHONHOME"] = env["PYTHONPATH"] = "/pal-fixture-no-python"
    if env.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
        args = ["valgrind", "--error-exitcode=99", "--leak-check=full",
                "--show-leak-kinds=all", "--errors-for-leak-kinds=definite,indirect,possible",
                "--track-fds=yes", "--log-file=" + str(tmp_path / "memcheck.log"), *args]
    if stage:
        result = subprocess.run(args, capture_output=True, text=True, env=env, timeout=30)
        records = [json.loads(line) for line in result.stdout.splitlines()]
        assert result.returncode == 1 and not seen, (records, result.stderr)
        assert records[0]["stage"] == stage, records
        assert not any(record["event"] == "ready" for record in records)
        assert not (root / "pal.sock").exists()
    else:
        process = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
        try:
            assert select.select([process.stdout], [], [], 30)[0]
            ready = json.loads(process.stdout.readline())
            assert ready["event"] == "ready" and ready["channel_endpoints"] == ["fixture-socket"], ready
            assert not ready["review_provider_bound"]
            maps = Path(f"/proc/{process.pid}/maps")
            if maps.exists():
                loaded = maps.read_text()
                assert "libpython" not in loaded and "libpal_native_python_channel_image" not in loaded
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
                peer.settimeout(15)
                peer.connect(str(root / "pal.sock"))
                with peer.makefile("rb") as stream:
                    def send(request, text):
                        peer.sendall(pack_sidecar_message({"type": "user_message", "request_id": request,
                                                           "text": text, "attachments": []}))
                        replies = []
                        while True:
                            frame = read_sidecar_message_sync(stream)
                            assert frame["request_id"] == request
                            replies.append(frame)
                            if frame["type"] in ("llm_done", "done", "error"):
                                return replies
                    response = send("question", "Native declared graph without a language image.")
                    assert response[-1]["type"] == "llm_done"
                    assert "answer 1" in "".join(frame.get("text", "") for frame in response)
                    assert send("quit", "/quit")[-1]["type"] == "done"
            assert process.wait(timeout=30) == 0, process.stderr.read()
            assert len(seen) == 1 and not seen[0].get("tools")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=10)
    with (root / "packages/.runtime.lock").open("a") as guard:
        fcntl.flock(guard, fcntl.LOCK_EX | fcntl.LOCK_NB)
