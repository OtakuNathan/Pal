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
    ("malformed", None),
    ("dependency", None),
    ("duplicate", None),
    ("locked", "installed_language_root_lock"),
    ("migration", "endpoint_migration"),
])
def test_installed_language_distinguishes_optional_peers_from_mandatory_bindings(tmp_path, provider, mode, stage):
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
        source = (checkout / "python/pal/plugins_builtin/sqlite_vec_l3/plugin.toml").read_text()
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
        if stage is None:
            _installed_checklist_cycle(root, None, 0)
            assert not seen
            return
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
    ("enabled-cache", None),
    ("disabled-cache", None),
    ("enabled-memory", "installed_language_unavailable"),
    ("enabled-channel", "installed_language_unavailable"),
    ("missing-committed-memory", "review_provider_binding"),
    ("missing-enabled-checklist", None),
    ("missing-enabled-cache", None),
    ("incompatible-cache", None),
    ("malformed", None),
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
        source = (checkout / "python/pal/plugins_builtin/sqlite_vec_l3/plugin.toml").read_text()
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
    if mode == "missing-enabled-checklist":
        with sqlite3.connect(db) as connection:
            connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
                               ("plugin.enabled:checklist", "true", "fixture"))
    if mode == "missing-enabled-cache":
        with sqlite3.connect(db) as connection:
            connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
                               ("plugin.enabled:cache_reminder", "true", "fixture"))
    if mode in {"enabled-cache", "disabled-cache"}:
        manifest = root / "plugins/_builtin/cache_reminder/plugin.toml"
        manifest.parent.mkdir(parents=True)
        manifest.write_text((checkout / "python/pal/plugins_builtin/cache_reminder/plugin.toml").read_text())
        with sqlite3.connect(db) as connection:
            connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
                               ("plugin.enabled:cache_reminder", "true" if mode == "enabled-cache" else "false", "fixture"))
    if mode == "incompatible-cache":
        manifest = root / "plugins/_builtin/cache_reminder/plugin.toml"
        manifest.parent.mkdir(parents=True)
        manifest.write_text((checkout / "python/pal/plugins_builtin/cache_reminder/plugin.toml").read_text()
                            .replace('"llm:settings"', '"unrelated:settings"'))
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
                    # Actual cold owner selection determines the published
                    # human routes. No compatibility or model fallback is
                    # allowed for an absent optional module.
                    panel = send("commands", "/control")
                    assert panel[-1]["type"] == "done", panel
                    text = "".join(frame.get("text", "") for frame in panel)
                    assert "/model" in text and "/compact" in text and "/memory_review" in text
                    assert ("/cache_policy" in text) == (mode == "enabled-cache"), panel
                    policy = send("cache", "/cache_policy")
                    assert policy[-1]["type"] == ("done" if mode == "enabled-cache" else "error"), policy
                    assert not seen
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


def _installed_checklist_cycle(root, question, expected_checkpoint):
    import select
    import socket

    from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync

    executable = _build() / "native_resident_bootstrap_driver"
    command = [str(executable), "dialogue-installed-native", "--runtime-root", str(root)]
    env = _edge_environment()
    env["PYTHONHOME"] = env["PYTHONPATH"] = "/pal-fixture-no-python"
    if env.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
        log = root.parent / f"passive-memcheck-{expected_checkpoint}-{question is not None}.log"
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all",
                   "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", f"--log-file={log}", *command]
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
    try:
        assert select.select([process.stdout], [], [], 30)[0]
        ready = json.loads(process.stdout.readline())
        assert ready["event"] == "ready" and ready["checkpoint"] == expected_checkpoint, ready
        maps = Path(f"/proc/{process.pid}/maps")
        if maps.exists():
            assert "libpython" not in maps.read_text()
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

                if question:
                    assert send("question", question)[-1]["type"] == "llm_done"
                assert send("quit", "/quit")[-1]["type"] == "done"
        assert process.wait(timeout=30) == 0, process.stderr.read()
    finally:
        if process.poll() is None:
            process.kill()
            process.wait(timeout=10)


def _checklist_install_fixture(root, url):
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        connection.execute("DELETE FROM channel_endpoints")
        connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0, 0,
                            "{}", "{}", "created", "original", None))
    checkout = Path(__file__).resolve().parents[3]
    source = (checkout / "python/pal/plugins_builtin/checklist/plugin.toml").read_text()
    manifest = root / "plugins/_builtin/checklist/plugin.toml"
    manifest.parent.mkdir(parents=True)
    return db, manifest, source


def test_installed_checklist_owner_tracks_exact_declared_state(tmp_path, provider):
    from pal.memory.persistence.journal import open_resident_journal

    root = tmp_path / "runtime"
    url, seen = provider
    db, manifest, source = _checklist_install_fixture(root, url)
    _installed_checklist_cycle(root, "first declared graph question", 0)
    first = open_resident_journal(root, read_only=True).read()
    assert set(first["modules"]) == {"memory", "execution"}

    manifest.write_text(source)
    # A cold restore alone must not rewrite the authenticated checkpoint.
    _installed_checklist_cycle(root, None, first["sequence"])
    assert open_resident_journal(root, read_only=True).read() == first
    _installed_checklist_cycle(root, "second declared graph question", first["sequence"])
    second = open_resident_journal(root, read_only=True).read()
    assert set(second["modules"]) == {"memory", "execution", "checklist"}
    assert second["modules"]["checklist"] == {"schema_version": "1", "payload": {"plan": None}}
    assert first["modules"]["execution"]["payload"]["turn_contexts"].items() <= second["modules"]["execution"]["payload"]["turn_contexts"].items()

    with sqlite3.connect(db) as connection:
        connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)", ("plugin.enabled:checklist", "false", "fixture"))
    _installed_checklist_cycle(root, "third declared graph question", second["sequence"])
    third = open_resident_journal(root, read_only=True).read()
    assert set(third["modules"]) == {"memory", "execution"}
    assert second["modules"]["execution"]["payload"]["turn_contexts"].items() <= third["modules"]["execution"]["payload"]["turn_contexts"].items()
    assert len(seen) == 3
    assert all(question in json.dumps(seen[-1]) for question in (
        "first declared graph question", "second declared graph question", "third declared graph question",
    ))

    # An incompatible optional module remains absent, preserving the journal.
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE pal_runtime_settings SET setting_value='true' WHERE setting_key='plugin.enabled:checklist'")
    manifest.write_text(source.replace('version = "1.0.0"', 'version = "9.9.9"'))
    _installed_checklist_cycle(root, None, third["sequence"])
    assert open_resident_journal(root, read_only=True).read() == third and len(seen) == 3


def test_installed_checklist_retirement_preserves_nonempty_checkpoint(tmp_path, provider):
    from pal.memory.persistence.journal import open_resident_journal

    root = tmp_path / "runtime"
    url, seen = provider
    db, manifest, source = _checklist_install_fixture(root, url)
    driver = _build() / "native_dialogue_driver"
    subprocess.run([str(driver), "--seed-passive", str(root)], check=True, timeout=10)
    original = open_resident_journal(root, read_only=True).read()
    assert set(original["modules"]) == {"memory", "checklist"}
    assert original["modules"]["checklist"]["payload"]["plan"]
    manifest.write_text(source)
    with sqlite3.connect(db) as connection:
        connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)", ("plugin.enabled:checklist", "false", "fixture"))
    command = [str(_build() / "native_resident_bootstrap_driver"), "dialogue-installed-native", "--runtime-root", str(root)]
    result = subprocess.run(command, env=_edge_environment(), text=True, capture_output=True, timeout=30)
    records = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 1 and not seen, records
    assert records[0]["stage"] == "restore" and records[0]["fault"]["recovery_stage"] == "manifest"
    assert records[0]["fault"]["module"] == "checklist"
    assert "checklist" in records[0]["fault"]["extra_modules"]
    assert open_resident_journal(root, read_only=True).read() == original

    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE pal_runtime_settings SET setting_value='true' WHERE setting_key='plugin.enabled:checklist'")
    _installed_checklist_cycle(root, "question after exact checklist restore", original["sequence"])
    recovered = open_resident_journal(root, read_only=True).read()
    assert set(recovered["modules"]) == {"memory", "checklist", "execution"}
    assert recovered["modules"]["checklist"] == original["modules"]["checklist"]
    assert len(seen) == 1 and "private checklist note" in json.dumps(seen[0])


@pytest.mark.parametrize("previous_modules", [("memory",), ("memory", "checklist")])
def test_installed_core_only_reconciles_known_empty_predecessor(tmp_path, provider, previous_modules):
    from pal.memory.persistence.journal import open_resident_journal
    from tests.isolated_demo.developer.test_native_bundle_deployment import _run

    root = tmp_path / "runtime"
    url, seen = provider
    _checklist_install_fixture(root, url)
    build = _build()
    def artifact(identity):
        return {"identity": identity, "path": str(next(build.glob(f"pal_model_{identity}.*"))),
                "revision": "explicit-test"}
    manifest = root / "explicit.json"
    manifest.write_text(json.dumps({
        "schema": "pal.native.dialogue.v4", "modules": list(previous_modules),
        "shapes": [artifact("openai_completion")], "assemblies": [artifact("default_assembly")],
        "strategies": [artifact("common_strategies")], "transport": {"ca": "", "direct": True},
    }))
    _run(build / "pal-native", root, "old declared history\n/quit\n", extra=("--deployment", str(manifest)))
    previous = open_resident_journal(root, read_only=True).read()
    assert set(previous["modules"]) == set(previous_modules)
    if "checklist" in previous_modules:
        assert previous["modules"]["checklist"]["payload"] == {"plan": None}
    manifest.unlink()
    _installed_checklist_cycle(root, "new core-only history", previous["sequence"])
    current = open_resident_journal(root, read_only=True).read()
    assert set(current["modules"]) == {"memory", "execution"}
    assert len(seen) == 2 and "old declared history" in json.dumps(seen[-1])
    assert "old declared history" not in json.dumps(current["modules"]["execution"])


def test_installed_cache_control_selection_preserves_offline_settings(tmp_path, provider):
    import select
    import socket

    from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync

    root = tmp_path / "runtime"
    url, seen = provider
    db, _, _ = _checklist_install_fixture(root, url)
    checkout = Path(__file__).resolve().parents[3]
    path = root / "plugins/_builtin/cache_reminder/plugin.toml"
    source = (checkout / "python/pal/plugins_builtin/cache_reminder/plugin.toml").read_text()
    native = _build() / "pal-native"
    executable = _build() / "native_resident_bootstrap_driver"
    env = _edge_environment()
    env["PYTHONHOME"] = env["PYTHONPATH"] = "/pal-fixture-no-python"

    def configure(operation, *extra):
        return subprocess.run([str(native), "core", "cache-reminder", operation,
                               "--runtime-root", str(root), "--json", *extra],
                              capture_output=True, text=True, env=env, timeout=15)

    cycle_index = 0

    def cycle(selected):
        nonlocal cycle_index
        cycle_index += 1
        args = [str(executable), "dialogue-installed-native", "--runtime-root", str(root)]
        if env.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            args = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all",
                    "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes",
                    f"--log-file={tmp_path / f'cache-cycle-{cycle_index}.log'}", *args]
        process = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
        try:
            assert select.select([process.stdout], [], [], 30)[0]
            ready = json.loads(process.stdout.readline())
            assert ready["event"] == "ready", ready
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
                    if selected:
                        current = configure("show")
                        assert current.returncode == 0
                        value = json.loads(current.stdout)
                        if value["state"]["mode"] == "reminder":
                            assert value["timer_owner"] == "estimated_reminder" and value["activation"] == "live"
                    panel = send("help", "/control")
                    assert panel[-1]["type"] == "done", panel
                    text = "".join(frame.get("text", "") for frame in panel)
                    assert ("/cache_policy" in text) == selected, panel
                    control = send("policy", "/cache_policy keep-alive")
                    assert control[-1]["type"] == ("done" if selected else "error"), control
                    result = configure("show")
                    if selected:
                        assert result.returncode == 0, (result.stdout, result.stderr)
                        value = json.loads(result.stdout)
                        assert value["state"]["mode"] == "keep-alive" and value["timer_owner"] == "paid_heartbeat_and_compact" and value["activation"] == "live"
                    else:
                        assert result.returncode != 0, (result.stdout, result.stderr)
                        assert configure("configure", "--mode", "reminder").returncode != 0
                    assert send("quit", "/quit")[-1]["type"] == "done"
            assert process.wait(timeout=30) == 0, process.stderr.read()
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=10)

    assert configure("configure", "--mode", "reminder").returncode == 0
    cycle(False)  # absent declaration
    assert json.loads(configure("show").stdout)["state"]["mode"] == "reminder"
    path.parent.mkdir(parents=True)
    path.write_text(source)
    cycle(True)   # enabled by declaration
    assert json.loads(configure("show").stdout)["state"]["mode"] == "keep-alive"
    with sqlite3.connect(db) as connection:
        connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
                           ("plugin.enabled:cache_reminder", "false", "fixture"))
    cycle(False)  # a disabled declaration cannot touch the live settings
    assert json.loads(configure("show").stdout)["state"]["mode"] == "keep-alive"
    assert not seen

@pytest.mark.parametrize("selected", [True, False])
def test_live_native_plugin_inventory_distinguishes_declarations_and_mounts(tmp_path, provider, selected):
    import select
    import socket
    from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync
    from tests.isolated_demo.developer.test_native_plugin_roster import manifest

    root = tmp_path / "r"
    url, seen = provider
    db, checklist, source = _checklist_install_fixture(root, url)
    checklist.write_text(source)
    cache = root / "plugins/_builtin/cache_reminder/plugin.toml"
    cache.parent.mkdir()
    checkout = Path(__file__).resolve().parents[3]
    cache.write_text((checkout / "python/pal/plugins_builtin/cache_reminder/plugin.toml").read_text())
    # An unsupported declaration is observable, not imported or presented
    # as a live native owner. Its missing dependency remains explicit.
    manifest(root, "fixture-unmounted", dependencies=("missing-fixture",))
    def community(name, enabled=True):
        path = manifest(root, name, source="community", enabled=enabled)
        path.write_text(path.read_text().replace('["fixture:port"]', '[]'))

    community("fixture-disabled", enabled=False)
    with sqlite3.connect(db) as connection:
        for plugin in ("checklist", "cache_reminder"):
            connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
                               ("plugin.enabled:" + plugin, json.dumps(selected), "fixture"))
    native = _build() / "pal-native"
    env = _edge_environment()
    env["PYTHONHOME"] = env["PYTHONPATH"] = "/pal-fixture-no-python"
    offline = subprocess.run([str(native), "check-plugin-roster", "--runtime-root", str(root)],
                             capture_output=True, text=True, env=env, timeout=15)
    assert offline.returncode == 0, offline.stderr
    offline_rows = json.loads(offline.stdout)
    command = [str(_build() / "native_resident_bootstrap_driver"), "dialogue-installed-native", "--runtime-root", str(root)]
    if env.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
        command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all",
                   "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes",
                   f"--log-file={tmp_path / 'plugin-inventory-memcheck.log'}", *command]
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
    try:
        assert select.select([process.stdout], [], [], 30)[0]
        ready = json.loads(process.stdout.readline())
        assert ready["event"] == "ready", ready
        def request():
            return subprocess.run([str(native), "plugins", "inspect", "--runtime-root", str(root), "--json"],
                                  capture_output=True, text=True, env=env, timeout=15)
        def inspect():
            result = request()
            assert result.returncode == 0, (result.stdout, result.stderr)
            return json.loads(result.stdout)["state"]
        observed = inspect()
        assert observed["declaration_scope"] == "startup_snapshot" and not observed["complete_plugin_graph"]
        rows = {row["plugin_id"]: row for row in observed["declarations"]}
        assert set(rows) == {"checklist", "cache_reminder", "fixture-unmounted", "fixture-disabled"}
        for prior in offline_rows["rows"]:
            row = rows[prior["id"]]
            assert row["module_id"] == prior["module"]
            for key in ("version", "source", "enabled", "enabled_source", "removal_pending", "requires_plugins", "requires_ports", "channel_types"):
                assert row[key] == prior[key]
        assert observed["current"]["declaration_scope"] == "joined_read"
        for key in ("declarations", "dependency_order", "missing_dependencies", "persisted_without_manifest"):
            assert observed["current"][key] == observed[key]
        assert observed["dependency_order"] == offline_rows["dependency_order"]
        assert observed["missing_dependencies"] == offline_rows["missing"]

        assert rows["checklist"]["enabled"] is selected and rows["cache_reminder"]["enabled"] is selected
        assert rows["fixture-unmounted"]["enabled"] and not rows["fixture-disabled"]["enabled"]
        assert {"plugin": "fixture-unmounted", "dependency": "missing-fixture"} in observed["missing_dependencies"]
        assert {item["plugin_id"]: item["facet"] for item in observed["native_bindings"]} == (
            {"checklist": "checklist_state", "cache_reminder": "cache_control"} if selected else {})
        assert "private_fixture.never_import" not in json.dumps(observed)
        maps = Path(f"/proc/{process.pid}/maps")
        if maps.exists():
            assert "libpython" not in maps.read_text()
        # This is an observed startup declaration, never a claim of a
        # live reload after a preference change. The mounted graph stays.
        with sqlite3.connect(db) as connection:
            connection.execute("UPDATE pal_runtime_settings SET setting_value=? WHERE setting_key='plugin.enabled:checklist'",
                               (json.dumps(not selected),))
        community("fixture-later")
        changed = inspect()
        assert {k: v for k, v in changed.items() if k != "current"} == {
            k: v for k, v in observed.items() if k != "current"}
        current = {row["plugin_id"]: row for row in changed["current"]["declarations"]}
        assert set(current) == set(rows) | {"fixture-later"}
        assert current["checklist"]["enabled"] is not selected
        assert current["cache_reminder"] == rows["cache_reminder"]
        checklist.write_text("not valid toml [")
        try:
            damaged = inspect()
            assert damaged["declarations"] == observed["declarations"]
            assert damaged["native_bindings"] == observed["native_bindings"]
            assert not damaged["issues"]
            issue, = damaged["current"]["issues"]
            assert issue["location"] == "plugins/_builtin/checklist"
            assert issue["present"] and not issue["available"]
            assert issue["display_name"] == "Unknown Plugin"
            assert issue["code"] == "manifest_syntax"
            assert {item["plugin_id"] for item in damaged["current"]["declarations"]} == set(current) - {"checklist"}
        finally:
            checklist.write_text(source)
        assert inspect() == changed
        lock = root / "packages/.runtime.lock"
        old = lock.with_suffix(".old")
        lock.rename(old)
        lock.touch()
        try:
            failed = request()
            assert failed.returncode == 2, (failed.stdout, failed.stderr)
            assert "state" not in json.loads(failed.stdout)
        finally:
            old.replace(lock)
        assert inspect() == changed
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
            peer.settimeout(15)
            peer.connect(str(root / "pal.sock"))
            with peer.makefile("rb") as stream:
                peer.sendall(pack_sidecar_message({"type": "user_message", "request_id": "quit", "text": "/quit", "attachments": []}))
                while True:
                    frame = read_sidecar_message_sync(stream)
                    assert frame["request_id"] == "quit"
                    if frame["type"] in ("done", "error"):
                        assert frame["type"] == "done"
                        break
        assert process.wait(timeout=30) == 0, process.stderr.read()
    finally:
        if process.poll() is None:
            process.kill()
            process.wait(timeout=10)
    assert not seen
