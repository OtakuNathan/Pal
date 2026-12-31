from __future__ import annotations

import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate, relocated_bundle  # noqa: F401


def _manifest(root: Path, *, provider_id="fixture-provider", version="1.0.0", enabled=True,
              source="community", dependency=False):
    directory = root / "plugins" / source / provider_id
    directory.mkdir(parents=True, exist_ok=True)
    (directory / "plugin.toml").write_text(
        f'plugin_id={json.dumps(provider_id)}\n'
        f'version={json.dumps(version)}\n'
        # This intentionally points nowhere. A manifest is an installed
        # declaration, not authorization to import the entrypoint.
        'entrypoint="not_an_importable_fixture_entrypoint"\n'
        'lifecycle_protocol="raii.v1"\n'
        f'enabled_by_default={str(enabled).lower()}\n'
        + ('requires_ports=["fixture:unbound"]\n' if dependency else '')
        + '[channel]\nendpoint_types=["fixture_provider"]\n'
    )


def _external_row(connection, root: Path, socket=True):
    connection.execute("DELETE FROM channel_endpoints")
    connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                       ("fixture-external", "fixture_provider", "private-provider-binding", 1, None, None, 0, 1, 0, 0,
                        0, '{}', '{}', "created", "original", None))
    if socket:
        connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           ("fixture-socket", "socket", str(root / "pal.sock"), 1, None, None, 0, 1, 0, 0,
                            0, '{}', '{}', "created", "original", None))


def _edge_environment(mode="normal"):
    checkout = Path(__file__).resolve().parents[3]
    env = {**os.environ, "PYTHONPATH": f"{checkout / 'python'}:{checkout}", "PAL_NATIVE_CHANNEL_FIXTURE_MODE": mode,
           "PAL_SYNTHETIC_HOST_KEY": "private-fixture-key", "NO_PROXY": "127.0.0.1,localhost"}
    env.pop("PYTHONHOME", None)
    return env


def _language_registry(path: Path, *, module="tests.isolated_demo.developer.python_channel_fixture"):
    checkout = Path(__file__).resolve().parents[3]
    value = {
        "schema": 1, "python_executable": os.path.abspath(sys.executable),
        "search_paths": [str(checkout / "python"), str(checkout)],
        "providers": [{"provider": "fixture-provider", "version": "1.0.0",
                       "module": module, "kinds": ["fixture_provider"]}],
    }
    path.write_text(json.dumps(value))
    return path


def _native_image_args(build, root, registry):
    if not list(build.glob("libpal_native_python_channel_image.*")):
        pytest.skip("optional physical language image build not supplied")
    return [str(build / "pal-native"), "dialogue-configured-socket", "--runtime-root", str(root),
            "--language-adapters", str(registry)]


def _installed_language_args(build, root, extra_paths=()):
    from tests.isolated_demo.developer.portal_candidate import runtime_python
    if not list(build.glob("libpal_native_python_channel_image.*")):
        pytest.skip("optional physical language image build not supplied")
    checkout = Path(__file__).resolve().parents[3]
    paths = [*extra_paths, checkout / "python", checkout]
    command = [str(build / "pal-native"), "dialogue-configured-socket", "--runtime-root", str(root),
               "--installed-language-python", str(runtime_python(build, root))]
    for path in paths:
        command.extend(("--installed-language-path", str(path)))
    return command


def _conversation_replies(replies):
    # Status can overtake generation. Only /quit must wait for both terminals.
    assert len(replies) == 3 and replies[-1]["request"] == "python-private-2", replies
    by_id = {item["request"]: item for item in replies}
    return [by_id[f"python-private-{i}"] for i in range(3)]


@pytest.mark.parametrize("provider", ["provider_rejected"], indirect=True)
def test_physical_channel_receives_safe_submitted_failure(tmp_path, provider):
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    _manifest(root)
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
    registry = _language_registry(tmp_path / "language.json")
    result = subprocess.run(_native_image_args(_build(), root, registry), capture_output=True, text=True,
                            env=_edge_environment(), timeout=30)
    records = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 0 and len(seen) == 1, (records, result.stderr)
    failure, status, closed = [item["text"] for item in _conversation_replies([r for r in records if r["event"] == "python_reply"])]
    assert "HTTP 400" in failure and "The request was submitted." in failure, failure
    assert "private fixture refusal" not in failure and "model_extent" not in failure
    logs = [json.loads(line.removeprefix("pal-diag ")) for line in result.stderr.splitlines() if line.startswith("pal-diag ")]
    errors = [item for item in logs if item["event"] == "model_operation_failed"]
    assert len(errors) == 1 and errors[0]["stage"] == "generate_observe"
    assert errors[0]["http_status"] == 400 and errors[0]["model_extent"] == 2
    assert "private fixture refusal" not in result.stderr and "diagnostic" not in errors[0]
    assert "Pal status" in status and closed == "Closing native dialogue."
    assert records[-1]["delivered"] == 3


def test_native_model_choice_requires_exact_scope_and_token(tmp_path, provider):
    from tests.isolated_demo.developer.test_native_bundle_deployment import _insert_endpoint

    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    _manifest(root)
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
        _insert_endpoint(connection, url, "mirror")
    registry = _language_registry(tmp_path / "language.json")
    result = subprocess.run(_native_image_args(_build(), root, registry), capture_output=True, text=True,
                            env=_edge_environment("model-choice-native"), timeout=30)
    records = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 0, (records, result.stderr)
    replies = [item["text"] for item in records if item["event"] == "python_reply"]
    assert len(replies) == 7, replies
    assert r"Target model: mirror\-offline" in replies[0]
    assert all("This choice is no longer available" in replies[index] for index in (1, 2, 4)), replies
    assert r"Active model: mirror\-offline" in replies[3]
    assert "answer 1" in replies[5] and len(seen) == 1
    assert "ordinary after native choice" in json.dumps(seen[0])
    assert "model_switch_" not in json.dumps(seen[0])
    with sqlite3.connect(db) as connection:
        assert connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'").fetchone() == ("mirror-offline",)


def test_native_model_menu_rejects_wrong_scope_revision_and_replay(tmp_path, provider):
    from tests.isolated_demo.developer.test_native_bundle_deployment import _insert_endpoint
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    _manifest(root)
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
        _insert_endpoint(connection, url, "mirror")
    registry = _language_registry(tmp_path / "language.json")
    result = subprocess.run(_native_image_args(_build(), root, registry), capture_output=True, text=True,
                            env=_edge_environment("model-menu-native"), timeout=30)
    records = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 0, (records, result.stderr)
    replies = {item["request"]: item["text"] for item in records if item["event"] == "python_reply"}
    assert len(replies) == 16, replies
    assert all("This choice is no longer available" in replies[f"python-private-{i}"] for i in (2, 3, 4, 6, 8, 10, 13)), replies
    assert r"Active model: mirror\-offline" in replies["python-private-9"]
    assert "Thinking level: high" in replies["python-private-12"]
    assert len(seen) == 1 and seen[0]["reasoning_effort"] == "high"
    assert "ordinary after model menu choices" in json.dumps(seen[0])
    assert "model_menu_" not in json.dumps(seen[0])


def test_native_control_panel_exact_scope_revision_family_and_replay(tmp_path, provider):
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    _manifest(root)
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
    registry = _language_registry(tmp_path / "language.json")
    result = subprocess.run(_native_image_args(_build(), root, registry), capture_output=True, text=True,
                            env=_edge_environment("control-panel-native"), timeout=30)
    records = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 0, (records, result.stderr)
    replies = {item["request"]: item["text"] for item in records if item["event"] == "python_reply"}
    assert len(replies) == 14, replies
    assert all("This choice is no longer available" in replies[f"python-private-{i}"] for i in (2, 3, 4, 5, 7)), replies
    assert "Pal status" in replies["python-private-6"]
    assert "Debug log" in replies["python-private-9"]
    assert "Confirm reset" in replies["python-private-11"] or "Reset" in replies["python-private-11"], replies
    assert "Pal status" in replies["python-private-12"]
    assert not seen


def test_native_reset_card_requires_exact_scope_revision_and_choice(tmp_path, provider):
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    _manifest(root)
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
    registry = _language_registry(tmp_path / "language.json")
    result = subprocess.run(_native_image_args(_build(), root, registry), capture_output=True, text=True,
                            env=_edge_environment("reset-choice-native"), timeout=30)
    records = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 0, (records, result.stderr)
    replies = {item["request"]: item["text"] for item in records if item["event"] == "python_reply"}
    assert len(replies) == 14, replies
    assert all("This choice is no longer available" in replies[f"python-private-{index}"] for index in (3, 4, 5, 7, 11)), replies
    assert "Reset cancelled." in replies["python-private-6"]
    assert "Working dialogue reset." in replies["python-private-10"]
    assert len(seen) == 3
    wire = [json.dumps(body) for body in seen]
    assert "before reset card" in wire[1] and "after reset cancellation" in wire[1]
    assert "after reset confirmation" in wire[2] and "before reset card" not in wire[2]
    assert "after reset cancellation" not in wire[2]
    assert all("reset_card_" not in body for body in wire)


def _isolated_provider(args, env, root, budget, *, expected=b"native channel isolated kind="):
    import tempfile
    import time
    from tests.isolated_demo.developer.test_native_active_tools import _send_socket_turn

    # A bad edge should leave local control available. Drive shutdown through
    # that control after observing the fault, never via the broken provider.
    with tempfile.TemporaryFile() as diagnostics, subprocess.Popen(
            args, stdout=subprocess.PIPE, stderr=diagnostics, env=env, text=True) as proc:
        try:
            deadline = time.monotonic() + budget
            while proc.poll() is None:
                log = os.pread(diagnostics.fileno(), 65536, 0)
                if expected in log:
                    status = _send_socket_turn(root / "pal.sock", "/status", "recovery-status")
                    assert json.loads(status[0]["text"])["event"] == "status", status
                    assert _send_socket_turn(root / "pal.sock", "/quit", "recovery-quit")[-1]["type"] == "done"
                    break
                assert time.monotonic() < deadline, log
                time.sleep(.02)
            stdout, _ = proc.communicate(timeout=20)
            diagnostics.seek(0)
            return subprocess.CompletedProcess(args, proc.returncode, stdout, diagnostics.read().decode())
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()


@pytest.mark.parametrize("host", ["embedded-driver", "native-image", "installed-image"])
@pytest.mark.parametrize("mode", ["normal", "bad-input", "input-exception", "stale-token", "snapshot-refused", "bad-receipt", "lost-receipt", "render-failure", "render-timeout",
                                  "start-failure", "quiesce-failure", "stop-failure"])
def test_optional_python_physical_edge(tmp_path, provider, mode, host):
    if host == "installed-image":
        prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
        if not prefix:
            pytest.skip("requires an isolated installation")
        prefix = Path(prefix).resolve()
        build = prefix / "bin"
        assert list((prefix / "lib/pal-native").glob("libpal_native_python_channel_image.*"))
    else:
        build = _build()
    executable = build / "native_python_channel_driver"
    if host == "embedded-driver" and not executable.exists():
        pytest.skip("optional physical language bridge build not supplied")
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    _manifest(root)
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
        before = connection.execute("SELECT * FROM channel_endpoints").fetchall()
    env = _edge_environment(mode)
    registry = _language_registry(tmp_path / "language.json")
    if host == "installed-image":
        import shutil

        python = build / "python"
        site = Path(subprocess.check_output(
            [python, "-I", "-c", "import pal; print(pal.__path__[0])"], cwd=tmp_path, text=True,
        ).strip()).resolve().parent
        assert site.is_relative_to(prefix)
        shutil.copyfile(Path(__file__).with_name("python_channel_fixture.py"), tmp_path / "physical_fixture.py")
        declaration = json.loads(registry.read_text())
        declaration["python_executable"] = str(python)
        declaration["search_paths"] = [str(site), str(tmp_path)]
        declaration["providers"][0]["module"] = "physical_fixture"
        registry.write_text(json.dumps(declaration))
    if host != "embedded-driver":
        # The native image must use the explicit interpreter and import
        # roots, not ambient PYTHONHOME/PYTHONPATH or cwd.
        env["PYTHONHOME"] = env["PYTHONPATH"] = "/pal-fixture-no-python"
    previous_trace = 0
    for iteration in range(2 if mode == "normal" else 1):
        if host == "embedded-driver":
            args = [str(executable), str(root), "tests.isolated_demo.developer.python_channel_fixture"]
        elif host == "installed-image":
            args = [str(build / "pal-native"), "dialogue-configured-socket", "--runtime-root", str(root),
                    "--language-adapters", str(registry)]
        else:
            args = _native_image_args(build, root, registry)
        memcheck = os.environ.get("PAL_NATIVE_PYTHON_CHANNEL_MEMCHECK") == "1"
        if memcheck:
            args = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all",
                    "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *args]
        # A deliberately lost receipt must exercise the five-minute physical
        # delivery watchdog. Give normal teardown its usual independent margin.
        budget = (300 if mode == "lost-receipt" else 0) + (120 if memcheck else 30)
        isolated = mode in ("input-exception", "bad-input", "stale-token", "bad-receipt", "lost-receipt")
        if mode == "start-failure":
            result = _isolated_provider(args, env, root, budget, expected=b" startup refused")
        elif isolated:
            result = _isolated_provider(args, env, root, budget)
        else:
            result = subprocess.run(args, capture_output=True, text=True, env=env, timeout=budget)
        if memcheck:
            print(result.stderr)
        messages = [json.loads(line) for line in result.stdout.splitlines()]
        trace = [json.loads(line) for line in (root / "physical-lifecycle.jsonl").read_text().splitlines()]
        observed, previous_trace = trace[previous_trace:], len(trace)
        phases = [item["phase"] for item in observed]
        assert phases[:2] == ["portal-open", "start"] and phases[-2:] == ["quiesce", "stop"], observed
        assert len({item["ticket"] for item in observed}) == 1
        assert len({item["thread"] for item in observed[1:]}) == 1
        assert observed[0]["thread"] != observed[1]["thread"]
        if mode == "start-failure":
            assert result.returncode == 0 and not seen, (messages, result.stderr)
            assert phases == ["portal-open", "start", "quiesce", "stop"]
            assert messages[0]["event"] == "ready" and messages[-1]["event"] == "closed"
            assert " startup refused" in result.stderr
            return
        if mode in ("quiesce-failure", "stop-failure"):
            assert result.returncode == 1 and len(seen) == 1, (messages, result.stderr)
            assert any(item.get("remaining_hubs") == 1 for item in messages), messages
            assert messages[-1]["channel_cleanup_complete"] is False
            assert messages[-1]["language_retired"] is False
            assert "Physical provider cleanup failed: OSError" in result.stderr
            return
        if mode == "render-timeout":
            assert result.returncode == 0, (messages, result.stderr)
            assert len(seen) == 1
            assert "Physical presentation failed: TimeoutError" in result.stderr
            assert "receipt deadline expired" not in result.stderr
            assert messages[-1]["event"] == "closed" and messages[-1]["delivery_failed"] >= 1
            assert messages[-1]["delivered"] + messages[-1]["delivery_failed"] == 3
            return
        if mode == "render-failure":
            assert result.returncode == 0, (messages, result.stderr)
            assert len(seen) == 1
            assert "Physical presentation failed: OSError" in result.stderr
            assert messages[-1]["event"] == "closed" and messages[-1]["delivery_failed"] == 1
            assert messages[-1]["outbox_accepted"] == 3 and messages[-1]["delivered"] == 2
            return
        if mode == "snapshot-refused":
            assert result.returncode == 0 and not seen, (messages, result.stderr)
            ready, *replies, closed = messages
            assert ready["event"] == "ready" and closed["event"] == "closed"
            assert [item["request"] for item in replies] == [f"python-private-{i}" for i in range(3)]
            assert "Native human route identity refused" in replies[0]["text"]
            assert "private-fixture-peer" not in replies[0]["text"]
            assert "Pal status" in replies[1]["text"] and "> **State**:" in replies[1]["text"]
            assert replies[2]["text"] == "Closing native dialogue."
            from pal.channel.user_route import load_user_route
            assert not (root / "channel" / "last_user_route.json").exists()
            return
        if isolated:
            assert result.returncode == 0 and messages[-1]["event"] == "closed", (messages, result.stderr)
            assert "native channel isolated kind=" in result.stderr
            if mode == "input-exception":
                assert "Portal language operation refused" in result.stderr
                assert "private-fixture-internal-error" not in result.stdout + result.stderr
            if mode in {"bad-input", "input-exception", "stale-token"}:
                assert not seen
            else:
                assert len(seen) == 1
                assert messages[-1]["delivery_failed"] >= 1
                if mode == "lost-receipt":
                    assert "receipt deadline expired" in result.stderr
            return
        assert result.returncode == 0, (messages, result.stderr)
        ready, *replies, closed = messages
        assert ready["event"] == "ready" and ready["restored"] == bool(iteration)
        assert ready["channel_endpoints"] == ["fixture-socket", "fixture-external"]
        replies = _conversation_replies(replies)
        assert "Pal status" in replies[1]["text"] and "> **State**:" in replies[1]["text"]
        assert replies[2]["text"] == "Closing native dialogue."
        assert closed["event"] == "closed" and closed["outbox_accepted"] == closed["delivered"] == 3
        wire = json.dumps(seen[-1])
        assert "/status as ordinary user text" in wire and "external fixture question" in wire
        assert "private-fixture-peer" not in wire and "python-private-" not in wire
        with sqlite3.connect(db) as connection:
            assert connection.execute("SELECT * FROM channel_endpoints").fetchall() == before
        from pal.channel.user_route import load_user_route
        route = load_user_route(root / "channel" / "last_user_route.json")
        assert route.endpoint_id == "fixture-external"
        assert route.correlation_id == "python-private-0"
        assert route.reply_target == {"opaque_peer": "private-fixture-peer", "request": "python-private-0"}
    assert len(seen) == 2


@pytest.mark.parametrize("mode, expected", [
    ("missing", 5), ("wrong-version", 6), ("wrong-owner", 6),
    ("duplicate-kind", 3), ("dependency", 7), ("malformed", 5), ("bad-preference", 0),
])
def test_declared_provider_refusal_before_open(tmp_path, provider, mode, expected):
    executable = _build() / "native_python_channel_driver"
    if not executable.exists():
        pytest.skip("optional physical language bridge build not supplied")
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    if mode != "missing":
        _manifest(root, version="2.0.0" if mode == "wrong-version" else "1.0.0",
                  provider_id="wrong-owner" if mode == "wrong-owner" else "fixture-provider",
                  dependency=mode == "dependency")
    if mode == "duplicate-kind":
        _manifest(root, provider_id="claimant-two")
    if mode == "malformed":
        (root / "plugins/community/fixture-provider/plugin.toml").write_text("[broken")
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
        if mode == "bad-preference":
            connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
                               ("plugin.enabled:fixture-provider", "not-a-boolean", "fixture"))
        original = connection.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id").fetchall()
        original_preferences = connection.execute("SELECT * FROM pal_runtime_settings ORDER BY setting_key").fetchall()
    # A non-importable module is deliberately supplied: cold refusal must
    # precede all provider loading and provider callbacks.
    result = subprocess.run([str(executable), str(root), "not_an_importable_fixture_adapter"],
                            capture_output=True, text=True, env=_edge_environment(), timeout=30)
    messages = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 1 and not seen, (messages, result.stderr)
    assert messages[0]["stage"] == "configured_channel" and messages[0]["channel_code"] == expected, messages
    assert not any(item["event"] == "ready" for item in messages)
    assert not (root / "channel" / "last_user_route.json").exists()
    with sqlite3.connect(db) as connection:
        assert connection.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id").fetchall() == original
        assert connection.execute("SELECT * FROM pal_runtime_settings ORDER BY setting_key").fetchall() == original_preferences


@pytest.mark.parametrize("mode", ["manifest-disabled", "first-party-preference", "installed-preference", "retained-preference", "removal-pending"])
def test_declared_disabled_provider_stays_unmounted(tmp_path, provider, mode):
    import asyncio
    from pal.channel.endpoints.socket_protocol import pack_socket_message, read_socket_message
    from tests.isolated_demo.developer.test_native_bundle_deployment import _command, _environment

    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    _manifest(root, enabled=mode != "manifest-disabled", source="_builtin" if mode == "first-party-preference" else "community")
    if mode == "removal-pending":
        record = root / "packages/records/plugin-fixture-provider.json"
        record.parent.mkdir(parents=True)
        record.write_text('{"status":"uninstalling"}')
    with sqlite3.connect(db) as connection:
        _external_row(connection, root, socket=True)
        if mode == "first-party-preference":
            connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)", ("plugin.enabled:fixture-provider", "false", "fixture"))
        elif mode == "installed-preference":
            connection.executescript("""
                CREATE TABLE plugin_bundles (
                    plugin_id TEXT PRIMARY KEY NOT NULL, entrypoint TEXT NOT NULL,
                    version TEXT NOT NULL, filesystem_path TEXT NOT NULL,
                    enabled INTEGER NOT NULL, attached INTEGER NOT NULL,
                    config_blob JSON NOT NULL, last_load_status TEXT NOT NULL,
                    last_error TEXT, created_at TEXT NOT NULL, updated_at TEXT NOT NULL
                );
                INSERT INTO plugin_bundles VALUES
                    ('fixture-provider','private-entrypoint','1.0.0','private-path',0,1,'{}','loaded',NULL,'created','original');
                """)
            # Installed preference takes precedence over retained preference.
            connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
                               ("plugin.retained:fixture-provider", '{"enabled":true}', "fixture"))
        elif mode == "retained-preference":
            connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)", ("plugin.retained:fixture-provider", '{"enabled":false}', "fixture"))
        original = connection.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id").fetchall()
        original_preferences = connection.execute("SELECT * FROM pal_runtime_settings WHERE setting_key LIKE 'plugin.%' ORDER BY setting_key").fetchall()
        for operation in ("INSERT", "UPDATE", "DELETE"):
            connection.execute(f"CREATE TRIGGER deny_declared_{operation.lower()} BEFORE {operation} ON channel_endpoints "
                               "BEGIN SELECT RAISE(ABORT, 'configured admission is read-only'); END")

    async def run():
        # This executable has no registered Python factory and cannot
        # initialize Python. A disabled declaration is not an unknown
        # active route and should not block the configured human socket.
        if mode == "first-party-preference":
            driver = _build() / "native_python_channel_driver"
            if not driver.is_file():
                pytest.skip("optional physical language bridge build not supplied")
            # A registered factory is not enough to bypass a disabled
            # manifest preference. Its module cannot even be imported.
            args = [str(driver), str(root), "not_an_importable_fixture_adapter"]
            env = _edge_environment()
        else:
            args = _command(_build() / "pal-native", root, entry="dialogue-configured-socket")
            env = _environment()
        proc = await asyncio.create_subprocess_exec(
            *args, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=env,
        )
        error = asyncio.create_task(proc.stderr.read())
        writer = None
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            assert ready["event"] == "ready", ready
            assert ready["channel_endpoints"] == ["fixture-socket"] and ready["unmounted_channels"] == 1, ready
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
            writer.write(pack_socket_message({"type": "slash_command", "request_id": "private-local-quit", "text": "/quit"}))
            await writer.drain()
            while True:
                frame = await asyncio.wait_for(read_socket_message(reader), 10)
                assert frame["request_id"] == "private-local-quit"
                if frame["type"] == "done":
                    break
            closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 20))
            assert closed["event"] == "closed" and closed["delivered"] == 1, closed
            assert await asyncio.wait_for(proc.wait(), 20) == 0
        finally:
            if writer:
                writer.close()
                await writer.wait_closed()
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
            stderr = (await error).decode(errors="replace")
            if proc.returncode or os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                print(stderr)
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1" and mode != "first-party-preference":
                assert "ERROR SUMMARY: 0 errors" in stderr

    asyncio.run(run())
    assert not seen and not (root / "pal.sock").exists()
    with sqlite3.connect(db) as connection:
        assert connection.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id").fetchall() == original
        assert connection.execute("SELECT * FROM pal_runtime_settings WHERE setting_key LIKE 'plugin.%' ORDER BY setting_key").fetchall() == original_preferences


def test_native_image_registry_does_not_initialize_disabled_provider(tmp_path, provider):
    import asyncio
    from pal.channel.endpoints.socket_protocol import pack_socket_message, read_socket_message

    build = _build()
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    _manifest(root, enabled=False)
    with sqlite3.connect(db) as connection:
        _external_row(connection, root, socket=True)
    # An unimportable module and invalid ambient interpreter paths are
    # harmless because no physical language slot was selected.
    registry = _language_registry(tmp_path / "language.json", module="not_an_importable_fixture_adapter")
    args = _native_image_args(build, root, registry)
    memcheck = os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1"
    if memcheck:
        args = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all",
                "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *args]
    env = _edge_environment()
    env["PYTHONHOME"] = env["PYTHONPATH"] = "/pal-fixture-no-python"

    async def run():
        proc = await asyncio.create_subprocess_exec(*args, stdout=asyncio.subprocess.PIPE,
                                                    stderr=asyncio.subprocess.PIPE, env=env)
        error = asyncio.create_task(proc.stderr.read())
        writer = None
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            assert ready["event"] == "ready" and ready["channel_endpoints"] == ["fixture-socket"], ready
            assert ready["unmounted_channels"] == 1
            maps = Path(f"/proc/{proc.pid}/maps")
            if maps.exists():
                mapped = maps.read_text()
                assert "libpython" not in mapped and "pal_native_python_channel_image" not in mapped
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
            writer.write(pack_socket_message({"type": "slash_command", "request_id": "quit", "text": "/quit"}))
            await writer.drain()
            while (await asyncio.wait_for(read_socket_message(reader), 10))["type"] != "done":
                pass
            closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 20))
            assert closed["event"] == "closed"
            assert await asyncio.wait_for(proc.wait(), 20) == 0
        finally:
            if writer:
                writer.close()
                await writer.wait_closed()
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
            stderr = (await error).decode(errors="replace")
            if proc.returncode or memcheck:
                print(stderr)
            if memcheck:
                assert "ERROR SUMMARY: 0 errors" in stderr

    asyncio.run(run())
    assert not seen and not (root / "physical-lifecycle.jsonl").exists()


@pytest.mark.parametrize("bad", ["schema", "duplicate", "module", "image-path"])
def test_native_image_registry_strict_descriptor(tmp_path, provider, bad):
    build = _build()
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    _manifest(root)
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
    registry = _language_registry(tmp_path / "language.json")
    value = json.loads(registry.read_text())
    if bad == "schema":
        value["schema"] = 2
    elif bad == "module":
        value["providers"][0]["module"] = "../invalid.py"
    elif bad == "image-path":
        value["image"] = "/foreign/image.so"
    registry.write_text(json.dumps(value))
    if bad == "duplicate":
        registry.write_text(registry.read_text().replace('"schema": 1', '"schema": 2, "schema": 1'))
    result = subprocess.run(_native_image_args(build, root, registry), capture_output=True, text=True,
                            env=_edge_environment(), timeout=30)
    assert result.returncode == 1 and not seen, (result.stdout, result.stderr)
    assert json.loads(result.stdout.splitlines()[0])["stage"] == "physical_language_registry"
    assert not (root / "physical-lifecycle.jsonl").exists()


@pytest.mark.parametrize("image_mode", ["normal", "absent", "wrong-image", "wrong-abi"])
def test_relocated_native_language_image(tmp_path, provider, relocated_bundle, image_mode):
    import shutil

    executable, directory = relocated_bundle
    images = list(directory.glob("libpal_native_python_channel_image.*"))
    if not images:
        pytest.skip("optional physical language image build not supplied")
    assert len(images) == 1
    image = images[0]
    if image_mode == "absent":
        image.rename(image.with_suffix(".unused"))
    elif image_mode == "wrong-image":
        # A regular image with no language entry must not be admitted.
        other = next(directory.glob("pal_model_openai_completion.*"))
        shutil.copyfile(other, image)
    elif image_mode == "wrong-abi":
        other = next(_build().glob("libnative_physical_language_bad_abi.*"), None)
        assert other is not None, "missing incompatible ABI fixture"
        shutil.copyfile(other, image)
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    _manifest(root)
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
    registry = _language_registry(tmp_path / "language.json")
    env = _edge_environment()
    env["PYTHONHOME"] = env["PYTHONPATH"] = "/pal-fixture-no-python"
    for key in ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH"):
        env.pop(key, None)
    result = subprocess.run([str(executable), "dialogue-configured-socket", "--runtime-root", str(root),
                             "--language-adapters", str(registry)],
                            capture_output=True, text=True, env=env, timeout=30)
    messages = [json.loads(line) for line in result.stdout.splitlines()]
    if image_mode != "normal":
        assert result.returncode == 1 and not seen, (messages, result.stderr)
        assert not (root / "physical-lifecycle.jsonl").exists()
        assert not any(item["event"] == "ready" for item in messages)
        expected = {"absent": "image missing", "wrong-image": "entry symbol absent", "wrong-abi": "image ABI mismatch"}[image_mode]
        assert expected in result.stderr, result.stderr
        return
    assert result.returncode == 0 and len(seen) == 1, (messages, result.stderr)
    assert messages[0]["event"] == "ready" and messages[0]["channel_endpoints"] == ["fixture-socket", "fixture-external"]
    assert messages[-1]["event"] == "closed" and messages[-1]["delivered"] == 3


@pytest.mark.parametrize("mode", ["rich-image", "invalid-image", "image-no-vision"])
def test_actual_physical_channel_owns_normalized_image_body(tmp_path, provider, mode):
    build = _build()
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    _manifest(root)
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
        if mode != "image-no-vision":
            connection.execute("UPDATE llm_endpoints SET supports_vision=1,input_modalities_blob=?", (json.dumps(["text", "image"]),))
    registry = _language_registry(tmp_path / "language.json")
    args = _native_image_args(build, root, registry)
    stderrs: list[str] = []

    def run(selected, *, restored=False):
        env = _edge_environment(selected)
        env["PYTHONHOME"] = env["PYTHONPATH"] = "/pal-fixture-no-python"
        command = args
        if os.environ.get("PAL_NATIVE_PYTHON_CHANNEL_MEMCHECK") == "1":
            command = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--show-leak-kinds=all",
                       "--errors-for-leak-kinds=definite,indirect,possible", "--track-fds=yes", *args]
        result = subprocess.run(command, capture_output=True, text=True, env=env, timeout=90)
        assert result.returncode == 0, (result.stdout, result.stderr)
        stderrs.append(result.stderr)
        records = [json.loads(line) for line in result.stdout.splitlines()]
        ready, *replies, closed = records
        assert ready["event"] == "ready" and ready["restored"] == restored
        replies = _conversation_replies(replies)
        assert "Pal status" in replies[1]["text"] and "> **State**:" in replies[1]["text"]
        assert replies[2]["text"] == "Closing native dialogue."
        assert closed["event"] == "closed" and closed["outbox_accepted"] == closed["delivered"] == 3
        return replies[0]["text"]

    first_reply = run(mode)
    if mode == "invalid-image":
        # The channel's tuple shape is valid; the semantic owner must
        # reject invalid URI framing, not fetch anything or poison the lane.
        assert "Invalid native human semantic body" in first_reply
        assert "private-fixture-path" not in first_reply
        assert not seen
        return
    if mode == "image-no-vision":
        assert not seen
        assert first_reply == "Pal could not complete this turn. Pal could not complete the model request. Details are in the diagnostic log."
        assert "selected endpoint does not support image input" in stderrs[-1]
        return
    assert len(seen) == 1 and first_reply == "answer 1"
    first = next(message["content"] for message in seen[0]["messages"] if message["role"] == "user")
    assert [part["type"] for part in first] == ["text", "image_url", "text"]
    assert first[0]["text"] == "Compare image: "
    assert first[1]["image_url"]["url"] == "data:image/png;base64,YQ=="
    assert first[2]["text"] == " with this text."
    if os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT"):
        from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
        expected = _legacy(root, """
import json
from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR, ImagePartIR, LLMRequestIR, GenerationPolicyIR, WireShape
from pal.llm.shapes.base import ShapeContext
from pal.llm.shapes.openai_completion import OpenAICompletionCodec
msg=LLMMessageIR(MessageRole.USER, (TextPartIR("Compare image: "), ImagePartIR("data:image/png;base64,YQ==","image/png"), TextPartIR(" with this text.")))
request=LLMRequestIR((msg,), (), GenerationPolicyIR(max_output_tokens=64, tool_choice="none"))
encoded=OpenAICompletionCodec().encode(request, ShapeContext(WireShape.OPENAI_COMPLETION,"fixture-offline","offline",capabilities={"supports_vision":True}))
print(json.dumps(encoded.payload["messages"][0]["content"]))
""", {})
        assert first == expected
    # Actual native checkpoint recovery preserves the semantic body,
    # while provider reply/actor metadata never enters the model request.
    assert run("after-image", restored=True) == "answer 2"
    assert len(seen) == 2
    historical = next(message["content"] for message in seen[1]["messages"] if message["role"] == "user")
    assert historical == first
    assert "Follow up after image." in json.dumps(seen[1])
    assert all("private-fixture-peer" not in json.dumps(body) and "python-private-" not in json.dumps(body) for body in seen)


def _runtime_provider_manifest(root, *, provider_id="fixture-provider", version="1.0.0",
                               module="tests.isolated_demo.developer.python_channel_fixture",
                               enabled=True, folder="fixture-provider", native=True):
    directory = root / "channel" / "providers" / folder
    directory.mkdir(parents=True, exist_ok=True)
    manifest = directory / "provider.toml"
    if native and module == "pal.channel.native_installed_provider":
        (directory / "channel_host.py").write_text(f'from pal.channel.sidecar import run\nrun({provider_id!r}, __file__)\n')
        (directory / "sidecar.json").write_text(json.dumps({
            "protocol": "pal.sidecar.v1", "provider": provider_id,
            "tools": [], "continuous": True, "observations": True,
        }))
    manifest.write_text(
        f'provider_id={json.dumps(provider_id)}\nversion={json.dumps(version)}\n'
        'entrypoint="not_an_importable_fixture_entrypoint.py"\n'
        f'enabled={str(enabled).lower()}\n'
        + ('[native_physical]\nendpoint_types=["fixture_provider"]\n'
           f'module={json.dumps(module)}\n' if native else '')
    )
    return manifest


@pytest.mark.parametrize("mode, expected", [
    ("installed", None), ("installed-root", None), ("archived", None),
    ("wrong-module", 6), ("wrong-version", 6), ("wrong-owner", 6),
    ("duplicate-runtime", 5), ("duplicate-plugin", 3), ("duplicate-id", 5),
    ("legacy-only", 5), ("malformed", 5), ("symlink", 5),
])
def test_actual_installed_channel_provider_declaration(tmp_path, provider, mode, expected):
    url, seen = provider
    root = tmp_path / "runtime"
    db = _seed(root, url)
    manifest = _runtime_provider_manifest(
        root, native=mode != "legacy-only", folder="" if mode == "installed-root" else "fixture-provider",
        module="not_an_importable_fixture_adapter" if mode == "wrong-module" else "tests.isolated_demo.developer.python_channel_fixture",
        version="2.0.0" if mode == "wrong-version" else "1.0.0",
        provider_id="unrelated" if mode == "wrong-owner" else "fixture-provider",
    )
    if mode == "archived":
        _runtime_provider_manifest(root, folder="fixture-provider.packaged-backup-old")
        _runtime_provider_manifest(root, folder=".temporary")
        _runtime_provider_manifest(root, folder="another-provider", provider_id="other", native=False)
    elif mode == "duplicate-runtime":
        _runtime_provider_manifest(root, folder="second", provider_id="second")
    elif mode == "duplicate-plugin":
        _manifest(root, provider_id="second")
    elif mode == "duplicate-id":
        _runtime_provider_manifest(root, folder="second")
    elif mode == "malformed":
        manifest.write_text("[native_physical\n")
    elif mode == "symlink":
        content = manifest.read_bytes()
        manifest.unlink()
        outside = tmp_path / "outside.toml"
        outside.write_bytes(content)
        manifest.symlink_to(outside)
    before_manifest = manifest.read_bytes()
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
        original = connection.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id").fetchall()
    registry = _language_registry(tmp_path / "language.json")
    result = subprocess.run(_native_image_args(_build(), root, registry), capture_output=True, text=True,
                            env=_edge_environment(), timeout=30)
    messages = [json.loads(line) for line in result.stdout.splitlines()]
    if expected is None:
        assert result.returncode == 0 and len(seen) == 1, (messages, result.stderr)
        assert messages[0]["channel_endpoints"] == ["fixture-socket", "fixture-external"]
        assert messages[-1]["event"] == "closed" and messages[-1]["delivered"] == 3
    else:
        assert result.returncode == 1 and not seen, (messages, result.stderr)
        assert messages[0]["stage"] == "configured_channel" and messages[0]["channel_code"] == expected, messages
        assert not (root / "physical-lifecycle.jsonl").exists()
        assert not any(item["event"] == "ready" for item in messages)
    assert manifest.read_bytes() == before_manifest
    with sqlite3.connect(db) as connection:
        assert connection.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id").fetchall() == original


@pytest.mark.parametrize("derived", [False, True])
def test_disabled_installed_channel_provider_never_imported(tmp_path, provider, derived):
    import asyncio
    from pal.channel.endpoints.socket_protocol import pack_socket_message, read_socket_message

    url, seen = provider
    root = tmp_path / "runtime"
    db = _seed(root, url)
    _runtime_provider_manifest(root, enabled=False, module="not_an_importable_fixture_adapter")
    with sqlite3.connect(db) as connection:
        _external_row(connection, root, socket=True)
    registry = _language_registry(tmp_path / "language.json", module="not_an_importable_fixture_adapter")

    async def run():
        env = _edge_environment()
        env["PYTHONHOME"] = env["PYTHONPATH"] = "/pal-fixture-no-python"
        args = _installed_language_args(_build(), root) if derived else _native_image_args(_build(), root, registry)
        if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
            args = ["valgrind", "--error-exitcode=99", "--leak-check=full", "--track-fds=yes", *args]
        proc = await asyncio.create_subprocess_exec(*args, stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.PIPE, env=env)
        err = asyncio.create_task(proc.stderr.read())
        writer = None
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 30))
            assert ready["event"] == "ready" and ready["channel_endpoints"] == ["fixture-socket"], ready
            assert ready["unmounted_channels"] == 1
            maps = Path(f"/proc/{proc.pid}/maps")
            if maps.exists():
                assert "libpython" not in maps.read_text()
            reader, writer = await asyncio.open_unix_connection(root / "pal.sock")
            writer.write(pack_socket_message({"type": "slash_command", "request_id": "quit", "text": "/quit"}))
            await writer.drain()
            while (await asyncio.wait_for(read_socket_message(reader), 10))["type"] != "done":
                pass
            closed = json.loads(await asyncio.wait_for(proc.stdout.readline(), 20))
            assert closed["event"] == "closed"
            assert await asyncio.wait_for(proc.wait(), 20) == 0, await err
            if os.environ.get("PAL_NATIVE_DIALOGUE_MEMCHECK") == "1":
                diagnostic = (await err).decode(errors="replace")
                assert "ERROR SUMMARY: 0 errors" in diagnostic, diagnostic
                assert "definitely lost: 0 bytes" in diagnostic or "All heap blocks were freed" in diagnostic, diagnostic
        finally:
            if writer:
                writer.close()
                await writer.wait_closed()
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
            await err

    asyncio.run(run())
    assert not seen and not (root / "physical-lifecycle.jsonl").exists()


@pytest.mark.parametrize("mode", ["normal", "missing-contribution", "wrong-registration", "symlink-contribution", "start-failure"])
def test_actual_installed_physical_package_contribution(tmp_path, provider, mode):
    import shutil

    url, seen = provider
    root = tmp_path / "runtime"
    db = _seed(root, url)
    module = "pal.channel.native_installed_provider"
    manifest = _runtime_provider_manifest(root, module=module)
    folder = manifest.parent
    # Physical code really lives in the installed package and imports a
    # relative module. The invalid legacy entrypoint is never imported.
    shutil.copyfile(Path(__file__).with_name("python_channel_fixture.py"), folder / "physical_impl.py")
    contribution = folder / "native_physical.py"
    source = (
        "from .physical_impl import Provider\n"
        "from pal.channel.native_physical_provider import PhysicalRegistration\n"
        "def native_registration():\n"
        f"    return PhysicalRegistration('fixture-provider', {'2.0.0' if mode == 'wrong-registration' else '1.0.0'!r}, ('fixture_provider',), Provider)\n"
    )
    if mode == "symlink-contribution":
        outside = tmp_path / "outside.py"
        outside.write_text(source)
        contribution.symlink_to(outside)
    elif mode != "missing-contribution":
        contribution.write_text(source)
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
        original = connection.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id").fetchall()
    registry = _language_registry(tmp_path / "language.json", module=module)
    args = _native_image_args(_build(), root, registry)
    if mode == "normal":
        result = subprocess.run(args, capture_output=True, text=True, env=_edge_environment(mode), timeout=30)
    else:
        result = _isolated_provider(args, _edge_environment(mode), root, 30,
                                    expected=b" startup refused")
    messages = [json.loads(line) for line in result.stdout.splitlines()]
    trace = root / "physical-lifecycle.jsonl"
    if mode == "normal":
        assert result.returncode == 0 and len(seen) == 1, (messages, result.stderr)
        assert messages[0]["event"] == "ready" and messages[0]["channel_endpoints"] == ["fixture-socket", "fixture-external"]
        assert messages[-1]["event"] == "closed" and messages[-1]["delivered"] == 3
        phases = [json.loads(line)["phase"] for line in trace.read_text().splitlines()]
        assert phases == ["start", "render", "render", "render", "quiesce", "stop"]
    else:
        assert result.returncode == 0 and not seen, (messages, result.stderr)
        assert messages[0]["channel_endpoint"] == "fixture-socket"
        assert " startup refused" in result.stderr
        assert messages[-1]["event"] == "closed"
        if mode == "start-failure":
            phases = [json.loads(line)["phase"] for line in trace.read_text().splitlines()]
            assert phases == ["start", "quiesce", "stop"]
        else:
            assert not trace.exists()
    with sqlite3.connect(db) as connection:
        assert connection.execute("SELECT * FROM channel_endpoints ORDER BY endpoint_id").fetchall() == original


def test_native_physical_cache_notice_port_exact_detached_route(tmp_path):
    driver = _build() / "native_python_channel_driver"
    assert driver.is_file()
    result = subprocess.run([str(driver), "--cache-notice", str(tmp_path), "tests.isolated_demo.developer.python_channel_fixture"],
                            capture_output=True, text=True, env=_edge_environment("cache-notice-native"), timeout=20)
    assert result.returncode == 0, (result.stdout, result.stderr)
    values = [json.loads(line) for line in result.stdout.splitlines()]
    notices = [value for value in values if value["event"] in ("cache_notice", "cache_notice_withdraw", "cache_hot_result")]
    assert notices == [
        {"event": "cache_notice", "request": "python-private-0",
         "frames": [["cache_notice", "cache_warm_fixture", "compact-token", "dismiss-token", "disable-token", "50000", "60", "none"]]},
        {"event": "cache_hot_result", "request": "python-private-0",
         "frames": [["cache_hot_result", "cache_warm_result", "compacted", "", "0"]]},
        {"event": "cache_notice_withdraw", "request": "python-private-0", "frames": [["cache_notice_withdraw", "cache_warm_fixture"]]},
    ]


def test_native_python_queue_receipts_are_single_use_under_reentry_and_close(tmp_path):
    completed = subprocess.run(
        [_build() / "native_python_channel_driver", "--queue-receipts", tmp_path],
        capture_output=True, text=True, env=_edge_environment(), timeout=20,
    )
    assert completed.returncode == 0, (completed.stdout, completed.stderr)


def test_checklist_routes_withdraw_and_rebind_through_portal(tmp_path):
    root = tmp_path / "runtime"
    (root / "config").mkdir(parents=True)
    (root / "config/native_tool_providers.json").write_text(json.dumps({
        "modules": ["pal.plugins_builtin.checklist.native_tools"],
    }))
    completed = subprocess.run(
        [_build() / "native_python_channel_driver", "--tool-bindings", root],
        capture_output=True, text=True, env=_edge_environment(), timeout=20,
    )
    assert completed.returncode == 0, (completed.stdout, completed.stderr)
    assert json.loads(completed.stdout) == {"generation": 7, "fresh": True}


def test_native_channel_provider_reconnect_and_code_replacement(tmp_path):
    root = tmp_path / "runtime"
    folder = _runtime_provider_manifest(root, module="pal.channel.native_installed_provider").parent
    (folder / "revision.py").write_text('revision = "old"\n')
    (folder / "native_physical.py").write_text('''from pathlib import Path
from pal.channel.native_physical_provider import PhysicalRegistration
from .revision import revision

class Provider:
    def __init__(self, binding, offer):
        self.binding = binding

    async def start(self):
        with (self.binding.runtime_root / "order").open("a") as log:
            print(self.binding.endpoint, revision, file=log)

    async def render(self, handle, frames, kind):
        raise AssertionError("unexpected delivery")

    async def quiesce(self):
        pass

    async def stop(self):
        Path(__file__).with_name("revision.py").write_text('revision = "new"\\n')

def native_registration():
    return PhysicalRegistration("fixture-provider", "1.0.0", ("fixture_provider",), Provider)
''')
    result = subprocess.run(
        [str(_build() / "native_python_channel_driver"), "--channel-generations", str(root)],
        capture_output=True, text=True, env=_edge_environment("normal"), timeout=30,
    )
    assert result.returncode == 0, (result.stdout, result.stderr)
    assert json.loads(result.stdout) == {"changed": True}
    assert (root / "order").read_text().splitlines() == ["first old", "second old", "first old", "first new"]


def _watch_installed_provider(folder, mode):
    # Resident does not collect a plugin's stdout. Capture it in its private store.
    launcher = folder / "channel_host.py"
    launcher.write_text(
        "import os, sys\n"
        f"os.environ['PAL_NATIVE_CHANNEL_FIXTURE_MODE'] = {mode!r}\n"
        "sys.stdout = open(os.path.join(os.environ['PAL_PLUGIN_STATE'], 'events.jsonl'), 'a', buffering=1)\n"
        + launcher.read_text()
    )


def _observed_events(root, name="events.jsonl"):
    path = root / "sidecars/channel.fixture-provider" / name
    return [json.loads(line) for line in path.read_text().splitlines()]


def test_installed_run_channel_generation_and_human_control(tmp_path, provider):
    import shutil
    from tempfile import TemporaryDirectory

    prefix = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    if not prefix:
        pytest.skip("requires an isolated installation")
    prefix = Path(prefix).resolve()
    python = prefix / "bin/python"
    site = Path(subprocess.check_output(
        [python, "-I", "-c", "import pal; print(pal.__path__[0])"], cwd=tmp_path, text=True,
    ).strip()).resolve().parent
    assert site.is_relative_to(prefix)
    url, seen = provider
    with TemporaryDirectory(dir="/tmp") as directory:
        root = Path(directory)
        with sqlite3.connect(_seed(root, url)) as connection:
            _external_row(connection, root, socket=True)
        folder = _runtime_provider_manifest(root, module="pal.channel.native_installed_provider").parent
        shutil.copyfile(Path(__file__).with_name("python_channel_fixture.py"), folder / "physical_impl.py")
        (folder / "native_physical.py").write_text('''from .physical_impl import Provider, PhysicalRegistration
def native_registration():
    return PhysicalRegistration("fixture-provider", "1.0.0", ("fixture_provider",), Provider)
''')
        _watch_installed_provider(folder, "normal")
        env = {k: v for k, v in os.environ.items()
               if not k.startswith("PAL_NATIVE_") and k not in {"PYTHONHOME", "PYTHONPATH"}}
        env.update(PAL_SYNTHETIC_HOST_KEY="private-fixture-key", NO_PROXY="127.0.0.1,localhost")
        result = subprocess.run(
            [prefix / "bin/pal-native", "run", "--runtime-root", root, "--installed-language-python",
             python, "--installed-language-path", site], cwd=root, capture_output=True, text=True, env=env, timeout=30,
        )
        assert result.returncode == 0, (result.stdout, result.stderr)
        events = [json.loads(line) for line in result.stdout.splitlines()]
        replies = [e for e in _observed_events(root) if e["event"] == "python_reply"]
        replies = _conversation_replies(replies)
        assert "Usage" in replies[1]["text"] and "Closing native dialogue" in replies[2]["text"], replies
        assert len(seen) == 1 and "external fixture question" in json.dumps(seen[0])
        assert "private-fixture-peer" not in json.dumps(seen[0])
        assert events[-1]["event"] == "closed" and events[-1]["delivered"] == 3
        lifecycle = _observed_events(root, "physical-lifecycle.jsonl")
        assert [e["phase"] for e in lifecycle] == ["start", "render", "render", "render", "quiesce", "stop"]
        assert len({e["ticket"] for e in lifecycle}) == 1

@pytest.mark.parametrize("mode", ["missing-close", "noncallable-close"])
def test_missing_required_queue_port_refuses_before_open(tmp_path, provider, mode):
    url, seen = provider
    root = tmp_path / "r"
    db = _seed(root, url)
    _manifest(root)
    with sqlite3.connect(db) as connection:
        _external_row(connection, root)
    registry = _language_registry(tmp_path / "language.json")
    result = _isolated_provider(_native_image_args(_build(), root, registry), _edge_environment(mode),
                                root, 30, expected=b" startup refused")
    assert result.returncode == 0, (result.stdout, result.stderr)
    assert "Portal language operation refused" in result.stderr
    assert not seen and not (root / "physical-lifecycle.jsonl").exists()
    assert json.loads(result.stdout.splitlines()[0])["event"] == "ready"


def test_installed_physical_tool_round_joins_mailbox_and_preserves_opening_route(tmp_path):
    import shutil
    from pal.foundation import PalV2Database
    from pal.proactive import ProactiveRepository
    from tests.test_native_proactive_tools import _role_schema
    import time
    from tempfile import TemporaryDirectory, TemporaryFile
    from tests.native_service_fixture import ServiceDiagnostics
    from tests.isolated_demo.developer.test_native_active_tools import (
        _message_texts, _start_model_server, _text_reply, _tool_calls_reply,
    )

    if not (prefix := os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")):
        pytest.skip("requires an isolated installation")
    prefix = Path(prefix).resolve()
    python = prefix / "bin/python"
    site = Path(subprocess.check_output(
        [python, "-I", "-c", "import pal; print(pal.__path__[0])"], cwd=tmp_path, text=True,
    ).strip()).resolve().parent
    assert site.is_relative_to(prefix)
    requests = []

    def respond(body):
        requests.append(body)
        if len(requests) == 1:
            return _tool_calls_reply("first", [("inventory", "list_proactive_tasks", {})])
        return _text_reply(f"reply{len(requests)}", f"Answer {len(requests)}.")

    server, url = _start_model_server(respond)
    try:
        with TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            with sqlite3.connect(_seed(root, url)) as connection:
                _external_row(connection, root, socket=True)
                connection.execute("UPDATE llm_endpoints SET context_window=65536")
                _role_schema(root, connection)
            owner = PalV2Database(root / "pal.sqlite3")
            try:
                repo = ProactiveRepository(owner=owner)
                owner.peewee_db.create_tables([repo.definitions, repo.runs])
            finally:
                owner.close()
            from tests.isolated_demo.developer.portal_candidate import declare
            declare(root, "proactive", site=site)
            folder = _runtime_provider_manifest(root, module="pal.channel.native_installed_provider").parent
            shutil.copyfile(Path(__file__).with_name("python_channel_fixture.py"), folder / "physical_impl.py")
            (folder / "native_physical.py").write_text(
                'from .physical_impl import Provider, PhysicalRegistration\n'
                'def native_registration():\n'
                '    return PhysicalRegistration("fixture-provider", "1.0.0", ("fixture_provider",), Provider)\n'
            )
            _watch_installed_provider(folder, "interjection")
            env = _edge_environment("interjection")
            env.pop("PYTHONPATH", None)
            command = [prefix / "bin/pal-native", "run", "--runtime-root", root, "--installed-language-python",
                       python, "--installed-language-path", site]
            with TemporaryFile() as log:
                process = subprocess.Popen(command, cwd=root, stdout=subprocess.PIPE, stderr=log, text=True, env=env)
                try:
                    receipts = ServiceDiagnostics()
                    receipts.bind(process, log)
                    receipts.wait("plugin proactive initial registered", deadline=time.monotonic() + 15)
                    (root / "sidecars/channel.fixture-provider/proactive-ready").touch()
                    output, _ = process.communicate(timeout=30)
                    assert process.returncode == 0, (output, os.pread(log.fileno(), 4096, 0))
                finally:
                    if process.poll() is None:
                        process.kill()
                        process.wait()
            events = [json.loads(line) for line in output.splitlines()]
            replies = {item["request"]: item["text"] for item in _observed_events(root) if item["event"] == "python_reply"}
            assert len(requests) == 2, replies
            assert replies["python-private-0"] == "Answer 2."
            assert all(replies[f"python-private-{i}"] == "" for i in (1, 2))
            assert replies["python-private-3"] == "Message added to the active conversation. Its response will be delivered there."
            assert "Closing native dialogue" in replies["python-private-4"]
            assert events[-1]["delivered"] == 5 and events[-1]["delivery_failed"] == 0
            inventory = next(m for m in requests[1]["messages"] if m.get("tool_call_id") == "inventory")
            assert "Configured proactive tasks:" in _message_texts({"messages": [inventory]}), inventory
            second = _message_texts(requests[1])
            assert second.index("same actor addition one") < second.index("same actor addition two")
            assert second.index("same actor addition two") < second.index("other actor question")
            assert "private-fixture-peer" not in json.dumps(requests)
    finally:
        server.shutdown()
        server.server_close()
