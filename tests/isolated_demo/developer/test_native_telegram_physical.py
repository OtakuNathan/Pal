from __future__ import annotations

import asyncio
import hashlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
from types import SimpleNamespace
from unittest.mock import AsyncMock

import pytest

from pal.channel.native_physical_provider import PhysicalBinding
from pal.channel.native_physical_queue import NativePhysicalQueue, SLEEP_NOTICE_TEXT, SLEEP_NOTICE_EXTENT
from pal.shared.agent_io import ChannelDeliveryError, ResponseHandle
from tests.isolated_demo.developer.test_native_bundle_deployment import _build, _seed, provider, compact_gate  # noqa: F401
from tests.isolated_demo.developer.test_native_python_channel import (
    _edge_environment, _native_image_args, _installed_language_args, _isolated_provider,
)
from tests.runtime_channel_providers import load_runtime_channel_provider_module

MODULE = "pal.channel.native_installed_provider"
VERSION = "0.3.25"


def _endpoint_row(db, *, retain=False):
    with sqlite3.connect(db) as connection:
        if not retain:
            connection.execute("DELETE FROM channel_endpoints")
            connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                               ("fixture-socket", "socket", str(db.parent / "pal.sock"), 1, None, None, 0, 1, 0, 0,
                                0, "{}", "{}", "created", "original", None))
        connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           ("telegram-fixture", "telegram", "chat_user:100:200", 1, 4096, "MarkdownV2",
                            1, 1, 0, 1, 0, json.dumps({"bot_token": "offline-fixture-bot-token"}),
                            "{}", "fixture", "fixture", None))
        return connection.execute("SELECT * FROM channel_endpoints").fetchall()


def _installed_run(tmp_path, root, mode, *, derived=False, deployment=None):
    checkout = Path(__file__).resolve().parents[3]
    installed = root / "channel/providers/telegram"
    shutil.copytree(checkout / "providers/telegram", installed, ignore=shutil.ignore_patterns("__pycache__"))
    sdk = tmp_path / "sdk/telegram"
    sdk.mkdir(parents=True)
    fixture = "tests.isolated_demo.developer.telegram_physical_sdk_fixture"
    (sdk / "__init__.py").write_text(f"from {fixture} import Update, ReactionTypeEmoji, InlineKeyboardButton, InlineKeyboardMarkup, ForceReply\n")
    (sdk / "ext.py").write_text(f"from {fixture} import ApplicationBuilder, TypeHandler\n")
    (sdk / "request.py").write_text(f"from {fixture} import HTTPXRequest\n")
    (sdk / "error.py").write_text(f"from {fixture} import BadRequest\n")
    registry = tmp_path / "language.json"
    registry.write_text(json.dumps({
        "schema": 1, "python_executable": os.path.abspath(sys.executable),
        "search_paths": [str(sdk.parent), str(checkout / "python"), str(checkout)],
        "providers": [{"provider": "telegram", "version": VERSION, "module": MODULE, "kinds": ["telegram"]}],
    }))
    env = _edge_environment()
    env["PAL_NATIVE_TELEGRAM_FIXTURE_MODE"] = mode
    if mode == "same-actor-controls":
        env["PAL_FIXTURE_CONTROL_DIR"] = str(tmp_path)
    if mode in {"cache-owner-paid-cancel", "cache-owner-hot-cancel"}:
        env["PAL_NATIVE_PAID_FIXTURE_MARKER"] = str(tmp_path / "paid-start")
    # Inject the SDK into the isolated test provider, never the host launcher.
    events = tmp_path / "private-telegram-events.jsonl"
    stop = tmp_path / "request-resident-stop"
    env["PAL_FIXTURE_STOP_REQUEST"] = str(stop)
    if derived:
        script = installed / "channel_host.py"
        variables = {k: v for k, v in env.items() if k in {
            "PAL_NATIVE_TELEGRAM_FIXTURE_MODE", "PAL_NATIVE_PAID_FIXTURE_MARKER", "PAL_FIXTURE_CONTROL_DIR", "PAL_FIXTURE_STOP_REQUEST"}}
        script.write_text("import sys, os\n"
                          f"sys.path[:0] = {[str(sdk.parent), str(checkout), str(_build())]!r}\n"
                          f"os.environ.update({variables!r})\n"
                          f"sys.stdout = open({str(events)!r}, 'a', buffering=1)\n" + script.read_text())
    paths = [tmp_path / "fixture-sdk", sdk.parent] if mode.startswith("execution-consent-") else [sdk.parent]
    args = _installed_language_args(_build(), root, paths) if derived else _native_image_args(_build(), root, registry)
    if derived and "PAL_NATIVE_RELEASE_TEST_PREFIX" in os.environ:
        args[args.index("--installed-language-python")+1] = str(Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"])/"bin/python")
    if mode.startswith("execution-consent-") or mode in ("checklist-echo", "document"):
        args.append("--enable-tools")
    if deployment is not None:
        args.extend(("--deployment", str(deployment)))
    if os.environ.get("PAL_NATIVE_CACHE_OWNER_MEMCHECK") == "1":
        # The physical Python image has known import-only third-party
        # loss records; retain unsuppressed logs for exact comparison,
        # rather than treating a leak-exit-code as application behavior.
        args = ["valgrind", "--leak-check=full", "--show-leak-kinds=all", "--track-fds=yes",
                f"--log-file={tmp_path / 'memcheck.log'}", *args]
    try:
        timeout = 90 if os.environ.get("PAL_NATIVE_CACHE_OWNER_MEMCHECK") == "1" else 35
        if mode == "startup-failure":
            result = _isolated_provider(args, env, root, timeout, expected=b"channel recovery provider=telegram ")
        elif mode in ("cache-owner-stop", "cache-owner-early-stop", "cache-owner-unknown"):
            import time
            with subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env) as child:
                try:
                    deadline = time.monotonic() + timeout
                    while not stop.exists() and child.poll() is None and time.monotonic() < deadline:
                        time.sleep(0.01)
                    assert stop.exists(), "fixture did not reach cache notice"
                    child.terminate()
                    stdout, stderr = child.communicate(timeout=timeout)
                    result = subprocess.CompletedProcess(args, child.returncode, stdout, stderr)
                finally:
                    if child.poll() is None:
                        child.kill()
                        child.communicate()
        else:
            result = subprocess.run(args, capture_output=True, text=True, env=env, timeout=timeout)
        if events.is_file():
            result.stdout = events.read_text() + result.stdout
        return result
    except subprocess.TimeoutExpired as error:
        raise AssertionError((error.stdout, error.stderr)) from error


@pytest.mark.parametrize("mode", ["normal", "derived", "startup-failure", "send-failure", "cleanup-failure", "command-menu-failure", "image", "image-no-vision", "attachment-refused", "document"])
def test_actual_installed_telegram_physical(tmp_path, provider, mode):
    root = tmp_path / "runtime"
    url, seen = provider
    db = _seed(root, url)
    original = _endpoint_row(db)
    if mode == "document":
        from pal.plugins.layout import roster
        target = root / "plugins/_builtin/artifact"
        target.mkdir(parents=True)
        shutil.copyfile(Path(__file__).resolve().parents[3]/"python/pal/plugins_builtin/artifact/plugin.toml", target/"plugin.toml")
        (root / "config").mkdir()
        (root / "config/native_tool_providers.json").write_text(json.dumps(roster({"artifact": {"residency": "on_demand"}})))
    if mode == "image":
        with sqlite3.connect(db) as connection:
            connection.execute("UPDATE llm_endpoints SET supports_vision=1,input_modalities_blob=?", (json.dumps(["text", "image"]),))
    result = _installed_run(tmp_path, root, mode, derived=mode in ("derived", "document", "image"))
    messages = [json.loads(line) for line in result.stdout.splitlines()]
    menu = [item["commands"] for item in messages if item["event"] == "telegram_command_menu"]
    menu_button = [item for item in messages if item["event"] == "telegram_command_menu_button"]
    if mode in ("normal", "derived"):
        assert any(row["event"] == "telegram_typing" for row in messages), (messages, result.stderr)
    if mode == "startup-failure":
        assert not menu and not menu_button
        assert result.returncode == 0 and not seen, (messages, result.stderr)
        assert "channel recovery provider=telegram " in result.stderr
        assert any(item["event"] == "ready" and item["channel_endpoint"] == "fixture-socket" for item in messages)
        assert messages[-1]["event"] == "closed"
    else:
        assert any(item["event"] == "ready" for item in messages), (messages, result.stderr)
        ready = next(item for item in messages if item["event"] == "ready")
        assert ready["channel_endpoints"] == ["fixture-socket", "telegram-fixture"]
        assert len(menu) == 1
        # The diagnostic registry composition includes its configured
        # cache control; installed declaration mode does not mount it
        # unless the actual plugin is installed and enabled.
        expected = ["btw", "status", "interrupt", "log", "compact", "reset", "think", "model",
                    "refresh_llm_endpoint", "memory_review", "control"]
        if mode not in ("derived", "document", "image"):
            expected.append("cache_policy")
        assert [row["command"] for row in menu[0]] == expected
        assert all(row["description"] for row in menu[0])
        assert len(menu_button) == (0 if mode == "command-menu-failure" else 1)
        if mode == "command-menu-failure":
            assert "telegram control command menu update failed" in result.stderr
        if mode in ("image-no-vision", "attachment-refused"):
            assert not seen
        else:
            assert len(seen) == 1
            wire = json.dumps(seen[0])
            if mode == "image":
                body = next(message["content"] for message in seen[0]["messages"] if message["role"] == "user")
                assert body == [
                    {"type": "text", "text": "/caption is ordinary image text"},
                    {"type": "image_url", "image_url": {"url": "data:image/jpeg;base64,YWJj"}},
                ]
            elif mode == "document":
                assert "Attachment: notes.md" in wire and "inspect_artifact_info" in wire
                assert "offline-document" not in wire and "private-document-content" not in wire
                assert "Native Telegram ordinary fixture" in wire
            else:
                assert "Native Telegram ordinary fixture" in wire
            for private in ("offline-fixture-bot-token", "telegram-fixture", "old-opaque-callback", "unpaired", "100:11",
                            "offline-image", "private-fixture-path"):
                assert private not in wire
        sends = [item for item in messages if item["event"] == "telegram_send"]
        assert len(sends) == 3, sends
        assert "Closing native dialogue" in sends[-1]["text"]
        assert sum("Pal status" in item["text"] for item in sends[:2]) == 1
        response = next(item["text"] for item in sends[:2] if "Pal status" not in item["text"])
        if mode == "image-no-vision":
            assert response.replace("\\", "") == "Pal could not complete this turn. Pal could not complete the model request. Details are in the diagnostic log."
            assert "selected endpoint does not support image input" in result.stderr
        elif mode == "attachment-refused":
            assert "Artifact plugin" in response
        else:
            assert "answer 1" in response
        assert all(item["chat_id"] == 100 and item["message_thread_id"] == 7 for item in sends)
        assert [item["message"] for item in messages if item["event"] == "telegram_reaction"] == ([12, 13] if mode == "attachment-refused" else [11, 12, 13])
        assert len([item for item in messages if item["event"] == "telegram_callback_refused"]) == 1
        if mode == "cleanup-failure":
            assert result.returncode == 1, (messages, result.stderr)
            assert any(item.get("remaining_hubs") == 1 for item in messages)
        else:
            assert result.returncode == 0, (messages, result.stderr)
            closed = next(item for item in messages if item["event"] == "closed")
            assert closed["delivery_failed"] == int(mode == "send-failure")
            assert closed["delivered"] == 3 - int(mode == "send-failure") - int(mode == "attachment-refused")
    assert any(item["event"] == "telegram_shutdown" for item in messages)
    with sqlite3.connect(db) as connection:
        assert connection.execute("SELECT * FROM channel_endpoints").fetchall() == original


def test_actual_installed_telegram_native_model_controls(tmp_path, provider):
    from tests.isolated_demo.developer.test_native_bundle_deployment import _insert_endpoint
    root = tmp_path / "runtime"
    url, seen = provider
    db = _seed(root, url)
    original = _endpoint_row(db)
    with sqlite3.connect(db) as connection:
        _insert_endpoint(connection, url, "mirror")
    result = _installed_run(tmp_path, root, "model-controls", derived=True)
    messages = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 0, (messages, result.stderr)
    assert not [item for item in messages if item["event"] == "telegram_fixture_mismatch"], messages
    sends = [item["text"].replace("\\", "") for item in messages if item["event"] in ("telegram_send", "telegram_keyboard")]
    assert len(sends) == 11, sends
    assert "/model" in sends[0] and "/think [level]" in sends[0] and "/btw <question>" in sends[0]
    menu, = [item["commands"] for item in messages if item["event"] == "telegram_command_menu"]
    assert {row["command"] for row in menu} == {
        "btw", "control", "status", "interrupt", "model", "refresh_llm_endpoint",
        "log", "think", "compact", "reset", "memory_review",
    }
    for row in menu:
        assert "/" + row["command"] in sends[0] and row["description"] in sends[0]
    assert not any(row["command"] in {"confirm", "quit", "cache_policy"} for row in menu)
    assert "fixture-offline" in sends[1] and "mirror-offline" in sends[1] and "(active)" in sends[1]
    assert "/model <endpoint> <effort>" in sends[1]
    assert "Active:" in sends[1] and "context " in sends[1] and "max output " in sends[1]
    assert "Current:" in sends[2] and "off, low, high" in sends[2]
    assert "mirror-offline" in sends[3] and "off, low, high" in sends[3]
    assert "/confirm" in sends[4]
    assert "Target model: mirror-offline" in sends[4] and "Target thinking level: low" in sends[4]
    assert "mirror-offline" in sends[5] and "low" in sends[5]
    assert "high" in sends[6]
    assert "mirror-offline" in sends[7] and "high" in sends[7] and "Usage" in sends[7]
    assert "Token usage" in sends[7] and "not reported" in sends[7]
    assert "1 successful, 0 failed" in sends[9] and "20 input" in sends[9]
    for heading in ("🤖 Pal status", "🤖 LLM status", "🧠 Context", "📡 Requests", "💾 Prompt cache", "Cache policy",
                    "🗣️ Output", "💰 Billing", "🔌 By endpoint"):
        assert heading in sends[9]
    assert "Usage reporting coverage" in sends[9] and "Last request context" in sends[9]
    assert "Context window" in sends[7] and " tokens (" in sends[9]
    assert "not_planned" in sends[7] and "provider_automatic" in sends[9]
    assert "Breakpoints" in sends[9] and "Decision" in sends[9]
    assert len(seen) == 1
    wire = json.dumps(seen[0])
    assert "ordinary after changing settings" in wire
    assert "within 5 minutes to switch" not in wire and "Pal Control Panel" not in wire
    with sqlite3.connect(db) as connection:
        assert connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'").fetchone() == ("mirror-offline",)
        assert connection.execute("SELECT * FROM channel_endpoints").fetchall() == original


def test_actual_installed_telegram_native_model_confirmation_card(tmp_path, provider):
    from tests.isolated_demo.developer.test_native_bundle_deployment import _insert_endpoint
    root = tmp_path / "runtime"
    url, seen = provider
    db = _seed(root, url)
    _endpoint_row(db)
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE channel_endpoints SET binding_key='chat:100' WHERE endpoint_id='telegram-fixture'")
        original = connection.execute("SELECT * FROM channel_endpoints").fetchall()
        _insert_endpoint(connection, url, "mirror")
    result = _installed_run(tmp_path, root, "model-confirmation-card", derived=True)
    records = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 0, (records, result.stderr)
    callbacks = [item["text"] for item in records if item["event"] == "telegram_model_callback"]
    assert len(callbacks) == 7, callbacks
    assert callbacks[0] == "Switch requested. Wait for the result."  # physical admission, domain stale
    assert all("unavailable" in callbacks[index] for index in (1, 2, 3, 4, 6)), callbacks
    assert callbacks[5] == "Switch requested. Wait for the result."
    assert "Telegram switch callback acknowledgement failed: TimeoutError" in result.stderr
    sends = [item["text"].replace("\\", "") for item in records if item["event"] == "telegram_send"]
    assert any("This choice is no longer available" in item for item in sends), sends
    assert sum("Active model: mirror-offline" in item for item in sends) == 1
    assert any("Target thinking level: high" in item["text"] for item in records if item["event"] == "telegram_keyboard")
    keyboards = [item for item in records if item["event"] == "telegram_keyboard"]
    assert len(keyboards) == 2 and all(item["labels"] == ["Confirm switch", "Back to models"] for item in keyboards)
    assert keyboards[0]["message_id"] != keyboards[1]["message_id"]
    receipts = [e for e in records if e["event"] == "telegram_switch_receipt"]
    assert [e["message_id"] for e in receipts] == [k["message_id"] for k in keyboards]
    assert all("If Compact is needed" in e["text"] and "/status" in e["text"] for e in receipts)
    assert len(seen) == 1 and seen[0]["reasoning_effort"] == "high"
    assert "ordinary after exact card confirmation" in json.dumps(seen[0])
    assert "model_switch_" not in json.dumps(seen[0])
    with sqlite3.connect(db) as connection:
        assert connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'").fetchone() == ("mirror-offline",)
        assert connection.execute("SELECT * FROM channel_endpoints").fetchall() == original


def test_actual_installed_telegram_native_model_menu_card(tmp_path, provider):
    from tests.isolated_demo.developer.test_native_bundle_deployment import _insert_endpoint
    root = tmp_path / "runtime"
    url, seen = provider
    db = _seed(root, url)
    _endpoint_row(db)
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE channel_endpoints SET binding_key='chat:100' WHERE endpoint_id='telegram-fixture'")
        original = connection.execute("SELECT * FROM channel_endpoints").fetchall()
        _insert_endpoint(connection, url, "mirror")
    result = _installed_run(tmp_path, root, "model-menu-card", derived=True)
    records = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 0, (records, result.stderr)
    callbacks = [item["text"] for item in records if item["event"] == "telegram_menu_callback"]
    assert len(callbacks) == 16, callbacks
    keyboards = [e for e in records if e["event"] == "telegram_keyboard"]
    assert len(keyboards) == 10 and len({e["message_id"] for e in keyboards[:9]}) == 1
    assert keyboards[-1]["message_id"] != keyboards[0]["message_id"]
    edits = [e for e in records if e["event"] == "telegram_edit"]
    assert len(edits) == 8 and edits[-2]["widths"] == [1, 1, 1, 1]
    assert [e["message_id"] for e in records if e["event"] == "telegram_switch_receipt"] == [keyboards[-2]["message_id"]]
    assert "Select an endpoint for new turns" in keyboards[0]["text"]
    assert keyboards[0]["labels"][0] == "> offline (fixture-offline)"
    assert all("unavailable" in callbacks[i] for i in (1, 2, 4, 8, 10, 15)), callbacks
    assert all(callbacks[i] == "Selection received." for i in (0, 3, 5, 6, 7, 9, 11, 12, 14)), callbacks
    assert callbacks[13] == "Switch requested. Wait for the result."
    messages = [item["text"].replace("\\", "") for item in records if item["event"] == "telegram_send"]
    assert any("This choice is no longer available" in item for item in messages)
    assert sum("Active model: mirror-offline" in item for item in messages) == 1
    assert sum("Thinking level: low" in item for item in messages) == 1
    assert len(seen) == 1 and seen[0]["reasoning_effort"] == "low"
    assert "ordinary after native model menus" in json.dumps(seen[0])
    assert "model_menu_" not in json.dumps(seen[0])
    with sqlite3.connect(db) as connection:
        assert connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='active_llm_endpoint_id'").fetchone() == ("mirror-offline",)
        assert connection.execute("SELECT * FROM channel_endpoints").fetchall() == original


@pytest.mark.parametrize("cache", [False, True])
def test_actual_installed_telegram_native_control_panel(tmp_path, provider, cache):
    root = tmp_path / "runtime"
    url, seen = provider
    db = _seed(root, url)
    _endpoint_row(db)
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE channel_endpoints SET binding_key='chat:100' WHERE endpoint_id='telegram-fixture'")
    if cache:
        manifest = root / "plugins/_builtin/cache_reminder/plugin.toml"
        manifest.parent.mkdir(parents=True)
        manifest.write_text((Path(__file__).resolve().parents[3] / "python/pal/plugins_builtin/cache_reminder/plugin.toml").read_text())
    result = _installed_run(tmp_path, root, "cache-panel-card" if cache else "control-panel-card", derived=True)
    records = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 0, (records, result.stderr)
    callbacks = [item["text"] for item in records if item["event"] == "telegram_panel_callback"]
    widths = [e["widths"] for e in records if e["event"] == "telegram_edit"]
    resolved = [item for item in records if item["event"] == "telegram_panel_resolved"]
    keyboards = [item for item in records if item["event"] == "telegram_keyboard"]
    assert resolved and "Pal status" in resolved[0]["text"].replace("\\", "")
    assert resolved[0]["message_id"] == keyboards[0]["message_id"]
    assert keyboards[1]["message_id"] != keyboards[0]["message_id"]
    assert not any("Pal status" in item["text"].replace("\\", "") for item in records if item["event"] == "telegram_send")
    assert widths.count([3, 1]) == 2
    assert len(callbacks) == (23 if cache else 19), callbacks
    assert all("unavailable" in callbacks[i] for i in (0, 1, 2, 3, 5)), callbacks
    assert all(callbacks[i] == "Selection received." for i in (4, *range(6, len(callbacks)))), callbacks
    assert len(seen) == 1 and "ordinary after control panel" in json.dumps(seen[0])
    assert "control_panel_" not in json.dumps(seen[0]) and "cp1:" not in json.dumps(seen[0])
    assert len([item for item in records if item["event"] == "telegram_keyboard"]) == (18 if cache else 14)


def test_actual_installed_telegram_native_reset_confirmation_card(tmp_path, provider):
    root = tmp_path / "runtime"
    url, seen = provider
    db = _seed(root, url)
    _endpoint_row(db)
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE channel_endpoints SET binding_key='chat:100' WHERE endpoint_id='telegram-fixture'")
        original = connection.execute("SELECT * FROM channel_endpoints").fetchall()
    result = _installed_run(tmp_path, root, "reset-confirmation-card", derived=True)
    records = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 0, (records, result.stderr)
    callbacks = [item["text"] for item in records if item["event"] == "telegram_reset_callback"]
    assert len(callbacks) == 9, callbacks
    assert all("unavailable" in callbacks[i] for i in (0, 1, 2, 3, 5, 8)), callbacks
    assert all(callbacks[i] == "Selection received." for i in (4, 6, 7)), callbacks
    messages = [item["text"].replace("\\", "") for item in records if item["event"] == "telegram_send"]
    assert sum("Reset cancelled." in item for item in messages) == 1
    assert any("This choice is no longer available" in item for item in messages)
    keyboards = [item for item in records if item["event"] == "telegram_keyboard"]
    assert len(keyboards) == 4 and all(item["labels"] == ["Confirm Reset", "Cancel"] for item in keyboards)
    assert any(item["event"] == "telegram_keyboard_revoked" and item["message_id"] == keyboards[0]["message_id"] for item in records)
    assert len(seen) == 3
    wire = [json.dumps(body) for body in seen]
    assert "private conversation before reset" in wire[0] and "private conversation before reset" in wire[1]
    assert "private continuation after cancelled reset" in wire[1]
    assert "private conversation after confirmed reset" in wire[2] and "private conversation before reset" not in wire[2]
    assert "private continuation after cancelled reset" not in wire[2]
    assert all("reset_confirmation" not in body and "rr1:" not in body for body in wire)
    archive = [json.loads(line) for path in (root / "data/conversation-history").glob("*.jsonl") for line in path.read_text().splitlines()]
    assert any(row.get("text") == "private conversation before reset" for row in archive)
    assert any(row.get("text") == "private continuation after cancelled reset" for row in archive)
    with sqlite3.connect(db) as connection:
        assert connection.execute("SELECT * FROM channel_endpoints").fetchall() == original


def test_native_telegram_semantic_ingress_and_fixed_notice(tmp_path, monkeypatch, caplog):
    from telegram.error import NetworkError, TimedOut

    root = tmp_path / "runtime"
    db = _seed(root, "http://127.0.0.1:1")
    _endpoint_row(db)
    module = load_runtime_channel_provider_module("telegram", "native_physical")
    assert module.native_registration().auth_fields == ("bot_token",)
    queue = NativePhysicalQueue("telegram-fixture", lambda: None, sleep_notice=True, task_notice=True, task_attachment=True, task_card=True)
    physical = module.TelegramPhysical(PhysicalBinding(root, "telegram-fixture", "telegram", "telegram", VERSION, "physical-1"), queue.offer)
    endpoint = physical.endpoint

    async def run():
        # The endpoint's own SDK hooks are replaced only in this local
        # unit fixture; no real polling or sending is ever started.
        endpoint.start_async = AsyncMock()
        endpoint.stop_async = AsyncMock()
        endpoint._authorized = endpoint._polling_running = True
        endpoint.application = SimpleNamespace(bot=SimpleNamespace(
            send_message=AsyncMock(), set_message_reaction=AsyncMock(),
            get_file=AsyncMock(return_value=SimpleNamespace(file_size=3, download_as_bytearray=AsyncMock(return_value=bytearray(b"abc")))),
        ))
        await physical.start()
        def update(text, identity, **parts):
            return SimpleNamespace(callback_query=None, effective_message=SimpleNamespace(
                text=text, message_id=identity, message_thread_id=7,
                chat=SimpleNamespace(id=100), from_user=SimpleNamespace(id=200), **parts))
        monkeypatch.setattr(module, "_READ_BACKOFF", (0, 0))
        lookup = endpoint.application.bot.get_file
        remote = lookup.return_value
        lookup.side_effect = [NetworkError("private-url"), remote]
        remote.download_as_bytearray.side_effect = [TimedOut("private-token"), bytearray(b"abc")]
        await endpoint._on_update(update("/caption", 1, photo=[SimpleNamespace(file_id="private-file", file_size=3)]), None)
        value = queue.take_input()
        assert value is not None
        assert lookup.await_count == remote.download_as_bytearray.await_count == 2
        assert queue.take_input() is None
        assert "stage=get_file" in caplog.text and "stage=download" in caplog.text
        assert "private-url" not in caplog.text and "private-token" not in caplog.text
        actor, request, token, body = value
        assert body == (("text", "/caption"), ("image", "data:image/jpeg;base64,YWJj", "image/jpeg"))
        assert actor == "100:7:200" and request == "100:1"
        target = queue.route_snapshot(request, token, True)
        assert target and "private-file" not in target
        assert queue.submit((1, request, token, (("text", "first "),), 6, "preview")) == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == (1, 0, 6)
        endpoint.application.bot.send_message.assert_not_awaited()
        # A tool round closes its own streamed message while the route remains open.
        sent = endpoint.application.bot.send_message
        for ticket, frames, expected in (
            (101, (("text", "round"), ("message_end",)), "first round"),
            (102, (("text", "another round"), ("message_end",)), "another round"),
        ):
            assert queue.submit((ticket, request, token, frames, 9, "preview")) == 0
            assert await queue.render_one(physical.render)
            assert queue.take_receipt() == (ticket, 0, 9)
            assert sent.await_args.kwargs["text"] == expected
        assert sent.await_count == 2
        # A full prefix can be followed by only a marker. If a preview is
        # busy, the terminal batch can carry the unsubmitted boundary.
        assert queue.submit((103, request, token, (("text", "deferred"),), 9, "preview")) == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == (103, 0, 9)
        assert sent.await_count == 2
        frames = (("message_end",), ("text", "second"), ("complete", "generation", "stop"))
        assert queue.submit((104, request, token, frames, 9, "terminal")) == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == (104, 0, 9)
        assert [call.kwargs["text"] for call in sent.await_args_list] == [
            "first round", "another round", "deferred", "second",
        ]
        assert queue.submit_sleep_notice(3, request, target) == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == (3, 0, SLEEP_NOTICE_EXTENT)
        assert "切换记忆后端" in endpoint.application.bot.send_message.await_args.kwargs["text"]
        scope = "telegram-fixture:100:7:200"
        assert queue.submit_task_notice(4, scope, target, "task-1", "Observation complete") == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == (4, 0, 1)
        sent = endpoint.application.bot.send_message
        assert sent.await_args.kwargs["message_thread_id"] == 7
        assert sent.await_args.kwargs["text"] == "Observation complete"
        count = sent.await_count
        for invalid in ("telegram-fixture:100:8:200", "telegram-fixture:100:7:201"):
            assert queue.submit_task_notice(5, invalid, target, "task-2", "must not escape") == 0
            assert await queue.render_one(physical.render)
            assert queue.take_receipt() == (5, 1, 0)
        assert sent.await_count == count
        destination = module.native_registration().task_destination
        default_scope, default_target = destination(physical)
        assert default_scope == "telegram-fixture:100:root:200"
        assert json.loads(default_target)["message_id"] == ""
        binding = endpoint.binding
        endpoint.binding = type(binding).parse("chat:100")
        assert destination(physical) is None
        assert queue.submit_task_notice(55, default_scope, default_target, "stale", "must not escape") == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == (55, 1, 0)
        assert sent.await_count == count
        endpoint.binding = type(binding).parse("user:200")
        assert destination(physical)[0] == "telegram-fixture:200:root:200"
        endpoint.binding = binding
        sent.side_effect = TimeoutError("offline unknown")
        assert queue.submit_task_notice(6, scope, target, "task-3", "Observation complete") == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == (6, 2, 0)
        assert sent.await_count == count + 1
        sent.side_effect = None
        source = tmp_path / "verified"
        source.write_bytes(b"original")
        file = (str(source), "report.md", "text/markdown", "Task report", hashlib.sha256(b"original").hexdigest())
        endpoint.application.bot.send_document = AsyncMock()
        assert queue.submit_task_notice(7, scope, target, "task-4", file) == 0
        source.write_bytes(b"changed")
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == (7, 1, 0)
        endpoint.application.bot.send_document.assert_not_awaited()
        from pal.bunshin.task_cards import task_card
        from unittest.mock import patch
        for sequence, kind, filename in ((71, "full", "SKILL.md"), (72, "diff", "skill.diff")):
            content = "手册" * 4000
            view = dict(interaction_id="task_card_skill_test", interaction_kind="skill_review_" + kind,
                        text=content, buttons=[], inputs=[], items=[], revision="test", expires_at=None)
            with patch.object(endpoint, "_send_attachment_async", new_callable=AsyncMock) as send_file:
                assert queue.submit_task_notice(sequence, scope, target, filename, ("open", json.dumps(view))) == 0
                assert await queue.render_one(physical.render)
                assert queue.take_receipt() == (sequence, 0, 1)
                assert send_file.await_args.args[1].file_name == filename
                assert send_file.await_args.kwargs["pinned"] == content.encode()
        card = task_card({"event_kind": "clarification_requested", "clarification_id": "private-key",
                          "questions": [{"id": "source", "question": "Where?", "options": [{"label": "Local"}]}]})
        projection, tokens = card.project()
        sent.side_effect = [SimpleNamespace(message_id=n) for n in (81, 82, 83)]
        assert queue.submit_task_notice(8, scope, target, "task-5", ("open", json.dumps(projection))) == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == (8, 0, 1)
        keyboard = sent.await_args_list[-2].kwargs["reply_markup"].inline_keyboard
        callback = keyboard[0][0].callback_data
        assert callback.startswith("tc1:") and callback not in tokens
        cards = endpoint.memory_cards
        assert cards.callback((100, 7, 201), 82, callback) is None
        assert cards.callback((100, 8, 200), 82, callback) is None
        choice = cards.callback((100, 7, 200), 82, callback)
        assert choice and choice.body == ("interaction", card.identity, next(iter(tokens)), None)
        prompt = SimpleNamespace(message_id=83, text=sent.await_args.kwargs["text"])
        reply = SimpleNamespace(reply_to_message=prompt, text="Custom")
        used, choice = cards.input((100, 7, 200), reply)
        assert used and choice and choice.body[-1] == "Custom"
        endpoint.application.bot.edit_message_reply_markup = AsyncMock()
        sent.side_effect = None
        projection.update(buttons=[], inputs=[], text="Closed")
        assert queue.submit_task_notice(9, scope, target, "task-6", ("resolve", json.dumps(projection))) == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == (9, 0, 1)
        assert cards.callback((100, 7, 200), 82, callback) is None
        assert cards.input((100, 7, 200), reply) == (True, None)
        with pytest.raises(ChannelDeliveryError):
            await physical.render(ResponseHandle("telegram-fixture", {"chat_id": "999", "user_id": "200"}),
                                  (("text", SLEEP_NOTICE_TEXT),), "maintenance")
        before = endpoint.application.bot.get_file.await_count
        await endpoint._on_update(update("caption must not pass", 2, document=SimpleNamespace(mime_type="application/pdf", file_id="doc")), None)
        assert queue.take_input() is None and endpoint.application.bot.get_file.await_count == before
        assert "Artifact plugin" in endpoint.application.bot.send_message.await_args.kwargs["text"]
        assert not endpoint.mailbox.has_pending() and not endpoint.status_outbox
        assert endpoint._interaction_store is None and not endpoint.data_root.exists()
        await physical.stop()

    try:
        asyncio.run(run())
    finally:
        assert queue.close()


def test_telegram_attachment_read_boundaries(tmp_path, monkeypatch):
    from telegram.error import BadRequest, RetryAfter, TimedOut
    from pal.shared.agent_io import EndpointConfig

    module = load_runtime_channel_provider_module("telegram", "native_physical")
    endpoint = module.NativeTelegramEndpoint(
        endpoint=EndpointConfig("telegram-fixture", "telegram", "chat_user:100:200"),
        runtime_root=tmp_path, data_root=tmp_path / "private",
    )
    monkeypatch.setattr(module, "_READ_BACKOFF", (0, 0))
    endpoint.peer_call = object()
    ingest = AsyncMock()
    monkeypatch.setattr(module, "ingest", ingest)
    item = SimpleNamespace(file_id="private", file_size=3)

    async def run():
        lookup = AsyncMock()
        endpoint.application = SimpleNamespace(bot=SimpleNamespace(get_file=lookup))
        for error, count in [(BadRequest("invalid"), 1), (RetryAfter(30), 1), (TimedOut(), 3)]:
            lookup.reset_mock()
            lookup.side_effect = error
            with pytest.raises(ChannelDeliveryError) as failure:
                await endpoint._native_image(item, "image/jpeg")
            assert failure.value.reason == "native_file_lookup"
            assert lookup.await_count == count
        lookup.reset_mock()
        lookup.side_effect = None
        download = AsyncMock(side_effect=TimedOut())
        lookup.return_value = SimpleNamespace(file_size=3, download_as_bytearray=download)
        with pytest.raises(ChannelDeliveryError) as failure:
            await endpoint._native_file(item, "report.md")
        assert failure.value.reason == "native_file_download"
        assert download.await_count == 3 and lookup.await_count == 1
        download.side_effect = asyncio.CancelledError()
        with pytest.raises(asyncio.CancelledError):
            await endpoint._native_file(item, "report.md")
        assert download.await_count == 4
        download.side_effect = [bytearray(b"ab")]
        with pytest.raises(ChannelDeliveryError) as failure:
            await endpoint._native_image(item, "image/jpeg")
        assert failure.value.reason == "native_file_download"
        assert download.await_count == 5
        ingest.assert_not_awaited()
        download.side_effect = [TimedOut(), bytearray(b"abc")]
        await endpoint._native_file(item, "report.md")
        ingest.assert_awaited_once_with(endpoint.peer_call, "report.md", "", b"abc")

    asyncio.run(run())


def test_native_telegram_does_not_retry_unknown_physical_submission(tmp_path, monkeypatch):
    from telegram.error import BadRequest
    from pal.shared.agent_io import EndpointConfig

    module = load_runtime_channel_provider_module("telegram", "native_physical")
    endpoint_module = sys.modules[module.NativeTelegramEndpoint.__mro__[1].__module__]
    endpoint = module.NativeTelegramEndpoint(
        endpoint=EndpointConfig("telegram-fixture", "telegram", "chat_user:100:200"),
        runtime_root=tmp_path, data_root=tmp_path / "private",
    )
    endpoint.physical_ingress_only = True
    monkeypatch.setattr(endpoint_module, "_telegram_text_segments", lambda text, limit: [
        endpoint_module._TelegramTextSegment(rendered_text="formatted", fallback_text="plain", parse_mode="MarkdownV2")
    ])
    target = ResponseHandle("telegram-fixture", {"chat_id": "100", "user_id": "200"})

    async def run():
        send = AsyncMock(side_effect=OSError("unknown submission"))
        endpoint.application = SimpleNamespace(bot=SimpleNamespace(send_message=send))
        with pytest.raises(ChannelDeliveryError):
            await endpoint._send_reply_async(target, "fixture")
        assert send.await_count == 1
        send = AsyncMock(side_effect=[BadRequest("Can't parse entities: malformed"), None])
        endpoint.application.bot.send_message = send
        await endpoint._send_reply_async(target, "fixture")
        assert send.await_count == 2
        assert send.await_args_list[0].kwargs["parse_mode"] == "MarkdownV2"
        assert "parse_mode" not in send.await_args_list[1].kwargs and send.await_args_list[1].kwargs["text"] == "plain"

    asyncio.run(run())


@pytest.mark.parametrize("mode,derived", [("review-reject", False), ("review-edit", False), ("review-reject", True)])
def test_actual_installed_telegram_memory_review(tmp_path, provider, mode, derived):
    from tests.isolated_demo.developer.test_native_memory_review_control import _legacy, SEED, _rows, ORACLE_STEP

    root = tmp_path / "runtime"
    url, seen = provider
    db = _seed(root, url)
    _endpoint_row(db)
    # Chat-scoped pairing allows multiple users, so the physical
    # card's exact owner must still refuse another user in that chat.
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE channel_endpoints SET binding_key='chat:100' WHERE endpoint_id='telegram-fixture'")
    seed = SEED.replace("ControlRoute(endpoint, 'socket', {'session_id':'old-session'})",
                        "ControlRoute(endpoint, 'telegram', {'chat_id':'100','user_id':'200','thread_id':'7'})")
    seed = seed.replace("'fixture-socket'", "'telegram-fixture'")
    if derived:
        seed = seed.replace("storage.initialize()", "storage.create_initial()").replace("fixture-memory", "sqlite_vec_l3")
        manifest = root / "plugins/_builtin/sqlite_vec_l3/plugin.toml"
        manifest.parent.mkdir(parents=True, exist_ok=True)
        checkout = Path(__file__).resolve().parents[3]
        shutil.copyfile(checkout / "python/pal/plugins_builtin/sqlite_vec_l3/plugin.toml", manifest)
        ORACLE_STEP = ORACLE_STEP.replace("fixture-memory", "sqlite_vec_l3")
    seeded = _legacy(root, seed, "normal")
    batch = seeded["own"]["batch_id"]
    oracle = tmp_path / "oracle"
    (oracle / "memory").mkdir(parents=True)
    with sqlite3.connect(root / "memory/archive.sqlite3") as source, sqlite3.connect(oracle / "memory/archive.sqlite3") as target:
        source.backup(target)
    result = _installed_run(tmp_path, root, mode, derived=derived)
    assert result.returncode == 0, (result.stdout, result.stderr)
    events = [json.loads(line) for line in result.stdout.splitlines()]
    assert events[-1]["event"] == "closed"
    if derived:
        assert next(item for item in events if item["event"] == "ready")["review_provider_bound"]
    assert len(seen) == 1 and "ordinary after Memory review" in json.dumps(seen[0])
    for private in ("private review", "Human edited title", "stale correction", "must not persist"):
        assert private not in json.dumps(seen[0])
    callbacks = [item["text"] for item in events if item["event"] == "telegram_review_callback"]
    assert callbacks[:3] == ["This interaction is unavailable in the current native channel."] * 3
    assert callbacks.count("Selection received for review.") == (4 if mode == "review-edit" else 2)
    if mode == "review-edit":
        assert any(item["event"] == "telegram_prompt" for item in events)
        assert sum("Memory review input is unavailable" in item.get("text", "") for item in events) == 2
    keyboards = [item["message_id"] for item in events if item["event"] == "telegram_keyboard"]
    assert len(keyboards) == (5 if mode == "review-edit" else 2)
    assert len(set(keyboards)) == 1
    assert [item["message_id"] for item in events if item["event"] == "telegram_review_resolved"] == keyboards[:1]
    assert not any(item["event"] == "telegram_keyboard_revoked" for item in events)
    route = _rows(root)[batch]["route"]
    prior = _legacy(oracle, ORACLE_STEP, {"batch": batch, "route": route})
    operations = [("skip", "c1", "", None), ("submit", "", "", None)]
    if mode == "review-edit":
        operations = [("edit", "c1", "", None), ("field", "c1", "title", None),
                      ("save", "c1", "title", "Human edited title")] + operations
    for operation, candidate, field, value in operations:
        action = {"decision": operation, "revision": str(prior["state"]["revision"]), "candidate_id": candidate, "field": field}
        if value is not None:
            action["input_values"] = {"value": value}
        prior = _legacy(oracle, ORACLE_STEP, {"batch": batch, "route": route, "action": action})
    assert _rows(root)[batch] == prior["state"]
    assert _rows(root)[seeded["foreign"]["batch_id"]] == seeded["foreign"]


def test_model_menu_projection_requires_opaque_single_choice_rows():
    module = load_runtime_channel_provider_module("telegram", "native_memory_cards")
    value = {"interaction_id": "model_menu_fixture", "interaction_kind": "model_menu", "text": "Available models",
             "revision": "model_menu_fixture", "expires_at": None, "buttons": [[{"label": "Model", "token": "opaque"}]],
             "items": [], "inputs": []}
    assert module.parse_projection("open", json.dumps(value)).kind == "model_menu"
    for invalid in ({**value, "revision": "other"},
                    {**value, "buttons": [[]]},
                    {**value, "buttons": [[{"label": "Model", "token": "opaque", "command": "/model"}]]}):
        with pytest.raises(ChannelDeliveryError):
            module.parse_projection("open", json.dumps(invalid))


@pytest.mark.parametrize("action", ["Compact and switch", "Confirm switch"])
def test_switch_back_is_separate_from_consent(action):
    module = load_runtime_channel_provider_module("telegram", "native_memory_cards")
    value = {"interaction_id": "model_switch_fixture", "interaction_kind": "model_switch_confirmation",
             "text": "Switch?", "revision": "model_switch_fixture", "expires_at": None,
             "buttons": [[{"label": action, "token": "consent"}], [{"label": "Back to models", "token": "back"}]],
             "items": [], "inputs": []}
    assert module.parse_projection("open", json.dumps(value)).rows[1][0].token == "back"
    for invalid in ({"label": action, "token": "back"}, {"label": "Back to models", "token": "consent"}):
        value["buttons"][1] = [invalid]
        with pytest.raises(ChannelDeliveryError):
            module.parse_projection("open", json.dumps(value))


def test_control_panel_projection_is_opaque_and_distinct_from_model_menu():
    module = load_runtime_channel_provider_module("telegram", "native_memory_cards")
    value = {"interaction_id": "control_panel_fixture", "interaction_kind": "control_panel",
             "text": "Pal Control Panel", "revision": "control_panel_fixture", "expires_at": None,
             "buttons": [[{"label": "Pal Status", "token": "opaque"}]], "items": [], "inputs": []}
    assert module.parse_projection("open", json.dumps(value)).kind == "control_panel"
    for invalid in ({**value, "interaction_kind": "model_menu"},
                    {**value, "revision": "other"},
                    {**value, "buttons": [[{"label": "Pal Status", "token": "opaque", "command": "/status"}]]}):
        with pytest.raises(ChannelDeliveryError):
            module.parse_projection("open", json.dumps(invalid))
    with pytest.raises(ChannelDeliveryError):
        module.parse_projection("update", json.dumps(value))


def test_reset_card_requires_two_exact_opaque_choices():
    module = load_runtime_channel_provider_module("telegram", "native_memory_cards")
    value = {"interaction_id": "reset_fixture", "interaction_kind": "reset_confirmation",
             "text": "Reset working dialogue?", "revision": "reset_card_native-confirm", "expires_at": None,
             "buttons": [[{"label": "Confirm Reset", "token": "native-confirm"}],
                         [{"label": "Cancel", "token": "native-cancel"}]], "items": [], "inputs": []}
    assert module.parse_projection("open", json.dumps(value)).kind == "reset_confirmation"
    for invalid in ({**value, "revision": "other"},
                    {**value, "buttons": value["buttons"][:1]},
                    {**value, "buttons": [[{"label": "Confirm Reset", "token": "same"}],
                                          [{"label": "Cancel", "token": "same"}]]},
                    {**value, "buttons": [[{"label": "Other", "token": "native-confirm"}], value["buttons"][1]]}):
        with pytest.raises(ChannelDeliveryError):
            module.parse_projection("open", json.dumps(invalid))
    with pytest.raises(ChannelDeliveryError):
        module.parse_projection("update", json.dumps(value))


@pytest.mark.parametrize("case", ["in_place", "stale", "unknown", "long"])
def test_native_memory_review_inline_update(case):
    from pal.shared.agent_io import EndpointConfig
    from telegram.error import BadRequest

    module = load_runtime_channel_provider_module("telegram", "native_memory_cards")
    owner = module.MemoryCards()
    scope = (100, 7, 200)
    handle = ResponseHandle("endpoint", {"chat_id": "100", "thread_id": "7", "user_id": "200"})
    bot = SimpleNamespace(
        send_message=AsyncMock(side_effect=[SimpleNamespace(message_id=51), SimpleNamespace(message_id=52)]),
        edit_message_text=AsyncMock(),
        edit_message_reply_markup=AsyncMock(),
        send_document=AsyncMock(),
    )
    endpoint = SimpleNamespace(endpoint=EndpointConfig("endpoint", "telegram", "chat:100"),
                               _send_reply_async=AsyncMock(), application=SimpleNamespace(bot=bot))

    def projection(mode, revision, text, token=None):
        return module.parse_projection(mode, json.dumps({
            "interaction_id": "review", "interaction_kind": "memory_candidate_approval",
            "text": text, "revision": revision, "expires_at": None, "items": [], "inputs": [],
            "buttons": [[{"label": "Reject", "token": token}]] if token else [],
        }))

    def callback(call):
        return call.kwargs["reply_markup"].inline_keyboard[0][0].callback_data

    async def run():
        await owner.render(endpoint, handle, projection("open", "1", "First candidate", "first"))
        first = callback(bot.send_message.await_args)
        selection = owner.callback(scope, 51, first)
        assert selection and selection.body == ("interaction", "review", "first", None)
        assert "First candidate" in bot.send_message.await_args.kwargs["text"]
        owner.consume(selection)
        update = projection("update", "2", "Next candidate", "second")
        if case == "stale":
            bot.edit_message_text.side_effect = BadRequest("Message to edit not found")
        if case == "unknown":
            bot.edit_message_text.side_effect = TimeoutError("unknown edit outcome")
            with pytest.raises(TimeoutError):
                await owner.render(endpoint, handle, update)
            assert bot.send_message.await_count == 1
            assert owner.callback(scope, 51, callback(bot.edit_message_text.await_args)) is None
        elif case == "long":
            details = "🧪" * 2049  # 4098 UTF-16 units, not 2049.
            await owner.render(endpoint, handle, projection("update", "2", details, "second"))
            bot.edit_message_text.assert_not_awaited()
            bot.edit_message_reply_markup.assert_awaited_once_with(chat_id=100, message_id=51, reply_markup=None)
            assert bot.send_document.await_args.kwargs["filename"] == "memory-review.md"
            assert bot.send_message.await_count == 2
            assert owner.callback(scope, 52, callback(bot.send_message.await_args)) is not None
        else:
            await owner.render(endpoint, handle, update)
            assert bot.edit_message_text.await_args.kwargs["message_id"] == 51
            assert "Next candidate" in bot.edit_message_text.await_args.kwargs["text"]
            if case == "stale":
                assert bot.send_message.await_count == 2
                assert bot.send_message.await_args.kwargs["message_thread_id"] == 7
                target, current = 52, callback(bot.send_message.await_args)
                bot.edit_message_text.side_effect = None
            else:
                assert bot.send_message.await_count == 1
                target, current = 51, callback(bot.edit_message_text.await_args)
            selection = owner.callback(scope, target, current)
            assert selection and selection.body == ("interaction", "review", "second", None)
            assert owner.callback((100, 8, 200), target, current) is None
            assert owner.callback((100, 7, 201), target, current) is None
            await owner.render(endpoint, handle, projection("resolve", "3", "Memory review complete"))
            assert bot.edit_message_text.await_args.kwargs["message_id"] == target
            assert bot.edit_message_text.await_args.kwargs["reply_markup"] is None
            assert owner.callback(scope, target, current) is None
        assert owner.callback(scope, 51, first) is None
        endpoint._send_reply_async.assert_not_awaited()

    asyncio.run(run())


def test_native_memory_card_projection_failure_never_publishes_selection(tmp_path):
    from pal.shared.agent_io import EndpointConfig

    module = load_runtime_channel_provider_module("telegram", "native_memory_cards")
    value = {"interaction_id": "review-id", "interaction_kind": "memory_candidate_approval",
             "text": "A" * 5000, "revision": "1", "expires_at": None,
             "buttons": [[{"label": "Reject", "token": "native-reject"}]], "items": [], "inputs": []}
    wrong = {**value, "interaction_kind": "unrelated"}
    with pytest.raises(ChannelDeliveryError):
        module.parse_projection("open", json.dumps(wrong))
    with pytest.raises(ChannelDeliveryError):
        module.parse_projection("resolve", json.dumps(value))
    projection = module.parse_projection("open", json.dumps(value))
    card_owner = module.MemoryCards()
    emitted = []

    async def send_message(**kwargs):
        emitted.append(kwargs)
        raise OSError("physical keyboard receipt unknown")

    async def send_document(**kwargs):
        assert kwargs["filename"] == "memory-review.md"
        assert kwargs["document"].read() == b"A" * 5000

    endpoint = SimpleNamespace(endpoint=EndpointConfig("endpoint", "telegram", "chat:100"),
                               _send_reply_async=AsyncMock(),
                               application=SimpleNamespace(bot=SimpleNamespace(send_message=send_message, send_document=send_document)))
    handle = ResponseHandle("endpoint", {"chat_id": "100", "user_id": "200", "thread_id": "7"})

    async def run():
        with pytest.raises(OSError):
            await card_owner.render(endpoint, handle, projection)
        token = emitted[0]["reply_markup"].inline_keyboard[0][0].callback_data
        assert card_owner.callback((100, 7, 200), 1, token) is None
        endpoint._send_reply_async.assert_not_awaited()
        # An old ForceReply prompt cannot become a model input when the
        # card owner was replaced or the presentation never published.
        old = SimpleNamespace(reply_to_message=SimpleNamespace(message_id=9, text=module._PROMPT), text="correction")
        assert card_owner.input((100, 7, 200), old) == (True, None)

    asyncio.run(run())


@pytest.mark.parametrize("lost", [False, True])
def test_native_telegram_fixed_cache_notice_and_withdrawal(tmp_path, lost):
    root = tmp_path / "runtime"
    db = _seed(root, "http://127.0.0.1:1")
    _endpoint_row(db)
    module = load_runtime_channel_provider_module("telegram", "native_physical")
    queue = NativePhysicalQueue("telegram-fixture", lambda: None, interactive=True, cache_notice=True)
    physical = module.TelegramPhysical(PhysicalBinding(root, "telegram-fixture", "telegram", "telegram", VERSION, "physical-1"), queue.offer)
    endpoint = physical.endpoint

    async def scenario():
        endpoint.start_async = AsyncMock()
        endpoint.stop_async = AsyncMock()
        endpoint._authorized = endpoint._polling_running = True
        endpoint.application = SimpleNamespace(bot=SimpleNamespace(
            send_message=AsyncMock(return_value=SimpleNamespace(message_id=50)),
            edit_message_reply_markup=AsyncMock(), set_message_reaction=AsyncMock()))
        await physical.start()

        async def ordinary(identity):
            msg = SimpleNamespace(text="ordinary", message_id=identity, message_thread_id=7,
                                  chat=SimpleNamespace(id=100), from_user=SimpleNamespace(id=200))
            await endpoint._on_update(SimpleNamespace(callback_query=None, effective_message=msg), None)
            value = queue.take_input()
            assert value is not None
            _, request, token, _ = value
            target = queue.route_snapshot(request, token, True)
            assert queue.submit((identity, request, token, (("complete", "generation", "stop"),), 0, "terminal")) == 0
            assert await queue.render_one(physical.render)
            assert queue.take_receipt() == (identity, 0, 0)
            return request, target

        request, target = await ordinary(1)
        bot = endpoint.application.bot
        if lost:
            bot.send_message.side_effect = OSError("SDK receipt unknown")
        show = ("show", "cache_warm_fixture", "compact-token", "dismiss-token", "disable-token", 50000, 60, "none")
        assert queue.submit_cache_notice(10, request, target, show) == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == ((10, 1, 0) if lost else (10, 0, 1))
        kwargs = bot.send_message.await_args.kwargs
        assert "cache reuse is not guaranteed" in kwargs["text"] and "50,000" in kwargs["text"]
        button = kwargs["reply_markup"].inline_keyboard[0][0].callback_data
        query = SimpleNamespace(message=SimpleNamespace(message_id=50, message_thread_id=7, chat=SimpleNamespace(id=100)),
                                from_user=SimpleNamespace(id=200), data=button, id="cache-callback", answer=AsyncMock())
        assert endpoint.memory_cards.callback((100, 8, 200), 50, button) is None
        assert endpoint.memory_cards.callback((100, 7, 200), 51, button) is None
        if lost:
            assert endpoint.memory_cards.callback((100, 7, 200), 50, button) is None
        else:
            await endpoint._on_update(SimpleNamespace(callback_query=query), None)
            value = queue.take_input()
            assert value is not None
            _, choice_request, choice_token, body = value
            assert body == ("cache_notice", "cache_warm_fixture", "compact-token", None)
            assert endpoint.memory_cards.callback((100, 7, 200), 50, button) is None
            assert queue.submit((11, choice_request, choice_token, (("complete", "control", "stop"),), 0, "terminal")) == 0
            assert await queue.render_one(physical.render)
            assert queue.take_receipt() == (11, 0, 0)
        await ordinary(2)
        assert queue.submit_cache_notice(12, request, target, ("withdraw", "cache_warm_fixture")) == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == ((12, 1, 0) if lost else (12, 0, 1))
        if lost:
            bot.edit_message_reply_markup.assert_not_awaited()
        else:
            bot.edit_message_reply_markup.assert_awaited_once_with(chat_id=100, message_id=50, reply_markup=None)
        assert endpoint.memory_cards.callback((100, 7, 200), 50, button) is None
        await physical.stop()

    try:
        asyncio.run(scenario())
    finally:
        # Failure was reported by the exact withdrawal receipt above.
        # No detached cache route may pin a later endpoint transition.
        assert queue.fence(True) == 0
        assert queue.close()


@pytest.mark.parametrize("provider", ["cache_notice"], indirect=True)
@pytest.mark.parametrize("mode", ["cache-owner-dismiss", "cache-owner-disable", "cache-owner-expire", "cache-owner-compact",
                                   "cache-owner-stop", "cache-owner-early-stop", "cache-owner-unknown", "cache-owner-fallback-dismiss"])
def test_actual_installed_cache_reminder_owner(tmp_path, provider, mode):
    from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION
    root = tmp_path / "runtime"
    url, seen = provider
    declaration = {**DECLARATION, "prompt_cache": {"protocol": "openai_automatic", "reminder_ttl_seconds": 3 if mode.endswith("expire") else 30}}
    db = _seed(root, url, declaration)
    _endpoint_row(db)
    checkout = Path(__file__).resolve().parents[3]
    manifest = root / "plugins/_builtin/cache_reminder/plugin.toml"
    manifest.parent.mkdir(parents=True)
    manifest.write_text((checkout / "python/pal/plugins_builtin/cache_reminder/plugin.toml").read_text())
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET context_window=16000")
        connection.executemany("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
            [("cache_warm_deadline_min_prefix_tokens", "1024", "fixture"),
             ("cache_warm_deadline_lead_seconds", "30", "fixture")])
        if mode == "cache-owner-fallback-dismiss":
            connection.execute("INSERT INTO pal_runtime_settings VALUES(?,?,?)", ("cache_policy_mode", "keep-alive", "fixture"))
    result = _installed_run(tmp_path, root, mode, derived=True)
    events = [json.loads(line) for line in result.stdout.splitlines()]
    menu, = [item["commands"] for item in events if item["event"] == "telegram_command_menu"]
    assert any(row["command"] == "cache_policy" for row in menu)
    if mode.endswith("unknown"):
        assert result.returncode != 0
        assert any(e["event"] == "cache_reminder_diagnostic" and "withdrawal unconfirmed" in e["diagnostic"] for e in events)
        assert any(e["event"] == "error" and e.get("stage") == "common_resident_close" and not e["cache_owner_clean"] for e in events)
        assert not any(e["event"] == "telegram_keyboard_revoked" for e in events)
        assert len(seen) == 1
        return
    assert result.returncode == 0, (events, result.stderr)
    cards = [e["message_id"] for e in events if e["event"] == "telegram_keyboard"]
    withdrawn = [e["message_id"] for e in events if e["event"] == "telegram_keyboard_revoked"]
    assert cards and cards == withdrawn, events
    assert len(cards) == (2 if mode.endswith("dismiss") else 1)
    assert len(seen) == (2 if mode.endswith(("dismiss", "disable", "compact")) else 1)
    assert not any(body.get("tools") for body in seen)
    assert "cache_warm_" not in json.dumps(seen) and "Dismiss this reminder" not in json.dumps(seen)
    if mode.endswith("compact"):
        assert "Produce a bounded continuity checkpoint" in json.dumps(seen[-1])
    if mode.endswith("disable"):
        with sqlite3.connect(db) as connection:
            assert connection.execute("SELECT setting_value FROM pal_runtime_settings WHERE setting_key='cache_warm_deadline_enabled'").fetchone() == ("false",)


@pytest.mark.parametrize("provider", ["cache_paid", "cache_paid_cancel", "cache_paid_failed", "cache_paid_reasoning"], indirect=True)
def test_actual_installed_paid_cache_deadline(tmp_path, provider, request):
    from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION
    root = tmp_path / "runtime"
    url, seen = provider
    declaration = {"native_model": {**DECLARATION["native_model"], "assembly": "fixture_paid_assembly"},
                   "prompt_cache": {"protocol": "openai_responses_explicit", "mode": "explicit", "reminder_ttl_seconds": 10}}
    db = _seed(root, url, declaration)
    _endpoint_row(db)
    checkout = Path(__file__).resolve().parents[3]
    manifest = root / "plugins/_builtin/cache_reminder/plugin.toml"
    manifest.parent.mkdir(parents=True)
    manifest.write_text((checkout / "python/pal/plugins_builtin/cache_reminder/plugin.toml").read_text())
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET wire_shape='openai_response',context_window=100000")
        connection.executemany("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
            [("cache_warm_deadline_min_prefix_tokens", "1024", "fixture"),
             ("cache_warm_deadline_lead_seconds", "30", "fixture"),
             ("cache_policy_mode", "keep-alive", "fixture")])
    build = _build()
    def artifact(identity):
        image = next(build.glob(f"pal_model_{identity}.*"))
        return {"identity": identity, "path": str(image), "revision": "paid-cache-private-fixture"}
    deployment = root / "explicit.json"
    deployment.write_text(json.dumps({"schema": "pal.native.dialogue.v4", "modules": ["memory", "execution"],
        "shapes": [artifact("openai_response")], "assemblies": [artifact("fixture_paid_assembly")],
        "strategies": [artifact("common_strategies")], "transport": {"ca": "", "direct": True}}))
    mode = request.node.callspec.params["provider"]
    cancelled = mode == "cache_paid_cancel"
    fallback = mode in {"cache_paid_failed", "cache_paid_reasoning"}
    fixture = "cache-owner-" + mode.replace("cache_", "", 1).replace("_", "-")
    result = _installed_run(tmp_path, root, fixture, derived=True, deployment=deployment)
    events = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 0, (events, result.stderr)
    assert len(seen) == (2 if cancelled or fallback else 3), (seen, events, result.stderr)
    assert seen[0]["max_output_tokens"] == 64 and all(body["max_output_tokens"] == 16 for body in seen[1:])
    if fallback:
        cards = [e["message_id"] for e in events if e["event"] == "telegram_keyboard"]
        assert len(cards) == 1 and cards == [e["message_id"] for e in events if e["event"] == "telegram_keyboard_revoked"]
    else:
        expected = "1 attempts (0 successful, 1 failed)" if cancelled else "2 attempts (2 successful, 0 failed)"
        assert any(e["event"] == "telegram_send" and "Cache keep-alive" in e["text"].replace("\\", "")
                   and expected in e["text"].replace("\\", "") for e in events)
        assert not any(e["event"] == "telegram_keyboard" for e in events)
    assert not any(e["event"] == "telegram_send" and "PING" in e["text"] for e in events)


@pytest.mark.parametrize("outcome,card_mode", [
    ("compacted", "none"), ("unavailable", "none"), ("failed", "none"),
    ("compacted", "review"), ("compacted", "invalid"), ("compacted", "lost"),
])
def test_native_telegram_fixed_hot_compact_result(tmp_path, outcome, card_mode):
    module = load_runtime_channel_provider_module("telegram", "native_physical")
    root = tmp_path / "runtime"
    db = _seed(root, "http://127.0.0.1:1")
    _endpoint_row(db)
    queue = NativePhysicalQueue("telegram-fixture", lambda: None, interactive=True, cache_notice=True, cache_hot_result=True)
    physical = module.TelegramPhysical(PhysicalBinding(root, "telegram-fixture", "telegram", "telegram", VERSION, "physical-1"), queue.offer)
    endpoint = physical.endpoint

    async def scenario():
        endpoint.start_async = AsyncMock()
        endpoint.stop_async = AsyncMock()
        endpoint._authorized = endpoint._polling_running = True
        endpoint.application = SimpleNamespace(bot=SimpleNamespace(
            send_message=AsyncMock(return_value=SimpleNamespace(message_id=50)), set_message_reaction=AsyncMock()))
        await physical.start()
        msg = SimpleNamespace(text="ordinary", message_id=1, message_thread_id=7,
                              chat=SimpleNamespace(id=100), from_user=SimpleNamespace(id=200))
        await endpoint._on_update(SimpleNamespace(callback_query=None, effective_message=msg), None)
        _, request, token, _ = queue.take_input()
        target = queue.route_snapshot(request, token, True)
        assert queue.submit((1, request, token, (("complete", "generation", "stop"),), 0, "terminal")) == 0
        assert await queue.render_one(physical.render) and queue.take_receipt() == (1, 0, 0)
        bot = endpoint.application.bot
        bot.send_message.reset_mock()
        value = {"interaction_id": "review-id", "interaction_kind": "memory_candidate_approval",
                 "text": "Private review", "revision": "1", "expires_at": None,
                 "buttons": [[{"label": "Reject", "token": "native-reject"}]], "items": [], "inputs": []}
        card = json.dumps(value) if card_mode in ("review", "lost") else "{}" if card_mode == "invalid" else None
        if card_mode == "lost":
            bot.send_message.side_effect = [SimpleNamespace(message_id=48), OSError("unconfirmed card")]
        result = ("result", "cache_warm_hot", outcome, card, False)
        assert queue.submit_cache_notice(2, request, target, result) == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == ((2, 1, 0) if card_mode in ("invalid", "lost") else (2, 0, 1))
        assert queue.submit_cache_notice(3, request, target, result) == -1
        if card_mode == "invalid":
            bot.send_message.assert_not_awaited()
        else:
            expected = "Context compacted" if outcome == "compacted" else "Cache keep-alive ended"
            assert expected in bot.send_message.await_args_list[0].kwargs["text"].replace("\\", "")
            if card_mode in ("review", "lost"):
                assert bot.send_message.await_count == 2
                callback = bot.send_message.await_args_list[1].kwargs["reply_markup"].inline_keyboard[0][0].callback_data
                selected = endpoint.memory_cards.callback((100, 7, 200), 50, callback)
                assert (selected is not None) is (card_mode == "review")
        await physical.stop()

    try:
        asyncio.run(scenario())
    finally:
        assert queue.close()



@pytest.mark.parametrize("provider", ["cache_hot_compact", "cache_hot_compact_failed", "cache_hot_compact_cancel", "cache_hot_compact_proposal"], indirect=True)
def test_actual_installed_paid_hot_compact(tmp_path, provider, request):
    from tests.isolated_demo.developer.test_native_bundle_deployment import DECLARATION
    root = tmp_path / "runtime"
    url, seen = provider
    declaration = {"native_model": {**DECLARATION["native_model"], "assembly": "fixture_paid_assembly"},
                   "prompt_cache": {"protocol": "openai_responses_explicit", "mode": "explicit", "reminder_ttl_seconds": 11}}
    db = _seed(root, url, declaration)
    _endpoint_row(db)
    checkout = Path(__file__).resolve().parents[3]
    manifest = root / "plugins/_builtin/cache_reminder/plugin.toml"
    manifest.parent.mkdir(parents=True)
    manifest.write_text((checkout / "python/pal/plugins_builtin/cache_reminder/plugin.toml").read_text())
    proposal = request.node.callspec.params["provider"] == "cache_hot_compact_proposal"
    if proposal:
        from tests.isolated_demo.developer.test_native_compact_proposals import INITIALIZE
        from tests.isolated_demo.developer.test_native_memory_review_control import _legacy
        assert _legacy(root, INITIALIZE, None) == "initial"
        manifest = root / "plugins/_builtin/sqlite_vec_l3/plugin.toml"
        manifest.parent.mkdir(parents=True)
        shutil.copyfile(checkout / "python/pal/plugins_builtin/sqlite_vec_l3/plugin.toml", manifest)
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET wire_shape='openai_response',context_window=100000")
        connection.executemany("INSERT INTO pal_runtime_settings VALUES(?,?,?)",
            [("cache_warm_deadline_min_prefix_tokens", "1024", "fixture"),
             ("cache_warm_deadline_lead_seconds", "30", "fixture"),
             ("cache_policy_mode", "keep-alive", "fixture")])
    build = _build()
    def artifact(identity):
        image = next(build.glob(f"pal_model_{identity}.*"))
        return {"identity": identity, "path": str(image), "revision": "paid-hot-private-fixture"}
    deployment = root / "explicit.json"
    deployment.write_text(json.dumps({"schema": "pal.native.dialogue.v4", "modules": ["memory", "execution"],
        "shapes": [artifact("openai_response")], "assemblies": [artifact("fixture_paid_assembly")],
        "strategies": [artifact("common_strategies")], "transport": {"ca": "", "direct": True}}))
    mode = request.node.callspec.params["provider"].replace("cache_hot_compact", "cache-owner-hot").replace("_", "-")
    result = _installed_run(tmp_path, root, mode, derived=True, deployment=deployment)
    events = [json.loads(line) for line in result.stdout.splitlines()]
    assert result.returncode == 0, (events, result.stderr)
    assert len(seen) == 4 and seen[1]["max_output_tokens"] == 16, (seen, events)
    assert "Produce a bounded continuity checkpoint" in json.dumps(seen[2])
    assert all(not body.get("tools") for body in seen)
    rendered = [e["text"].replace("\\", "") for e in events if e["event"] == "telegram_send"]
    assert not any("PING" in text for text in rendered)
    installed = mode in {"cache-owner-hot", "cache-owner-hot-proposal"}
    assert any("Context compacted after cache keep-alive" in text for text in rendered) is installed
    assert ("Private hot checkpoint" in json.dumps(seen[3])) is installed
    assert ("first cache-owner ordinary question" in json.dumps(seen[3])) is not installed
    if mode == "cache-owner-hot-failed":
        assert any("automatic warm compact did not complete" in text for text in rendered)
    receipts = [e["receipt"] for e in events if e["event"] == "native_paid_hot_compact"]
    assert any(e.get("installed") is installed for e in receipts), (receipts, events)
    if proposal:
        from tests.isolated_demo.developer.test_native_compact_proposals import _states
        states = _states(root)
        assert len(states) == 1, states
        state = next(iter(states.values()))
        assert state["drafts"][0]["decision"] == "skipped", state
        assert state["route"]["endpoint_id"] == "telegram-fixture"
        assert next(e for e in events if e["event"] == "ready")["review_provider_bound"]


@pytest.mark.parametrize("allow", [True, False])
@pytest.mark.parametrize("policy", ["required", "on_request"])
def test_execution_consent_uses_only_originating_keyboard(tmp_path, allow, policy):
    from tests.isolated_demo.developer.test_native_active_tools import (
        _start_model_server, _tool_calls_reply, _text_reply, _message_texts,
    )
    requests = []

    def respond(req):
        requests.append(req)
        if len(requests) == 1:
            reply = _tool_calls_reply("r1", [("c1", "guarded", {"value": "demo"})], content="Checking consent")
        else:
            reply = _text_reply("done", "Consent checked.")
        if not req.get("stream"):
            return reply
        choice = reply["choices"][0]
        message = choice["message"]
        deltas = [{"role": "assistant", "reasoning_content": "private"},
                  {"content": message["content"][:4]}, {"content": message["content"][4:]}]
        if "tool_calls" in message:
            deltas.append({"tool_calls": [{"index": 0, **message["tool_calls"][0]}]})
        chunks = [{"id": reply["id"], "model": "offline", "choices": [{"index": 0, "delta": delta}]}
                  for delta in deltas]
        chunks.extend([{"choices": [{"index": 0, "delta": {}, "finish_reason": choice["finish_reason"]}]},
                       {"choices": [], "usage": reply["usage"]}])
        return b"".join(b"data: " + json.dumps(chunk).encode() + b"\n\n" for chunk in chunks) + b"data: [DONE]\n\n"

    server, url = _start_model_server(respond)
    try:
        root = tmp_path / "runtime"
        db = _seed(root, url)
        _endpoint_row(db)
        with sqlite3.connect(db) as conn:
            conn.execute("UPDATE llm_endpoints SET supports_streaming=?", (int(allow),))
        from tests.isolated_demo.developer.portal_candidate import declare, register_fixture, stage_sdk
        site = stage_sdk(root)
        register_fixture(root, _build(), site, "consent_fixture", f"POLICY = {policy!r}\n" + """
import time
from pal.execution.native_approval import Decision, Prompt
from pal.execution.native_tool_facet import FacetReceipt
from pal.shared.tool_outcomes import EffectOutcome, RetryDirective
from pal.execution.native_tool_facet import FacetToolDescriptor, FacetToolOutcome

PAL_TOOL_FACET_API = 3

def register_native_tools(register, root, set_approval_policy):
    async def handler(args, context):
        assert "run_async" not in context
        if POLICY == "on_request":
            async def prepare():
                request = context["request_approval"]
                prompt = Prompt("Review prepared " + args["value"], time.time() + 30)
                result = await request(prompt)
                assert await request(prompt) is Decision.CANCELLED
                return result
            if await prepare() is not Decision.APPROVED:
                return FacetToolOutcome(False, "approval_denied",
                    receipt=FacetReceipt("rejected", EffectOutcome.NOT_STARTED, RetryDirective.DO_NOT_RETRY))
        else:
            assert "request_approval" not in context
        with (root/'calls').open('a') as out:
            out.write(args['value'])
        return FacetToolOutcome(True, 'guarded effect delivered')
    register(FacetToolDescriptor(
        is_parallel_safe=False, alias='guarded', canonical='op_demo_guarded', description='Check consent', domain='consent', summary='Check consent', consent=POLICY,
        input_schema={'type': 'object', 'properties': {'value': {'type': 'string'}}},
    ), handler)
""")
        declare(root, "consent_fixture", site=site)
        result = _installed_run(tmp_path, root, "execution-consent-" + ("accept" if allow else "deny"), derived=True)
        messages = [json.loads(line) for line in result.stdout.splitlines()]
        assert result.returncode == 0 and len(requests) == 2, (messages, result.stderr)
        assert all(bool(req.get("stream")) == allow for req in requests)
        assert _message_texts(requests[1]).count("Include this clarification.") == 1
        assert [m["text"].replace("\\", "") for m in messages if m["event"] == "telegram_send"] == [
            "Checking consent", "Consent checked.", "Closing native dialogue.",
        ]
        assert [m["text"] for m in messages if m["event"] == "telegram_consent"] == [
            "Approval no longer available.", "Approval no longer available.",
            "Decision received.", "Approval no longer available.",
        ]
        assert sum(m["event"] == "telegram_keyboard_revoked" for m in messages) == 1
        if allow:
            assert (root / "sidecars/consent_fixture/calls").read_text() == "demo"
            assert "guarded effect delivered" in _message_texts(requests[-1])
        else:
            assert not (root / "sidecars/consent_fixture/calls").exists()
            assert "approval_denied" in _message_texts(requests[-1])
        assert "pal:consent:" not in json.dumps(requests)
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("deleted", [True, False])
def test_model_card_replacement_only_resends_on_proven_stale_target(deleted):
    from telegram.error import BadRequest
    module = load_runtime_channel_provider_module("telegram", "native_memory_cards")
    cards = module.MemoryCards()
    bot = SimpleNamespace(
        send_message=AsyncMock(side_effect=[SimpleNamespace(message_id=41), SimpleNamespace(message_id=42)]),
        edit_message_text=AsyncMock(side_effect=BadRequest("Message to edit not found") if deleted else TimeoutError()),
    )
    endpoint = SimpleNamespace(application=SimpleNamespace(bot=bot), endpoint=SimpleNamespace(send_policy={}))
    handle = ResponseHandle("tg", {"user_id": 200, "chat_id": 100, "thread_id": 7})

    async def emit(identity):
        projection = module.Projection("open", "model_menu", identity, identity, "Choose",
                                       ((module.Button("Choice", identity),),), ())
        await cards.render(endpoint, handle, projection)

    asyncio.run(emit("model_menu_first"))
    first = bot.send_message.await_args.kwargs["reply_markup"].inline_keyboard[0][0].callback_data
    if deleted:
        asyncio.run(emit("model_menu_second"))
        assert bot.send_message.await_count == 2
        assert bot.send_message.await_args.kwargs["message_thread_id"] == 7
    else:
        with pytest.raises(TimeoutError):
            asyncio.run(emit("model_menu_second"))
        assert bot.send_message.await_count == 1
    assert bot.edit_message_text.await_count == 1
    assert cards.callback((100, 7, 200), 41, first) is None


@pytest.mark.parametrize("status", ["success", "failed", "interrupted"])
@pytest.mark.parametrize("overlap", [False, True])
def test_native_telegram_turn_observations(tmp_path, status, overlap):
    import json
    from pal.shared.native_observations import post_core_observation

    root = tmp_path / "runtime"
    _endpoint_row(_seed(root, "http://127.0.0.1:1"))
    module = load_runtime_channel_provider_module("telegram", "native_physical")
    queue = NativePhysicalQueue("telegram-fixture", lambda: None)
    binding = PhysicalBinding(root, "telegram-fixture", "telegram", "telegram", VERSION, "physical-1")
    physical = module.TelegramPhysical(binding, queue.offer)
    endpoint = physical.endpoint
    empty = dict(turns=[], failures=[], safe_modes=[], sleeping=False)
    turn = dict(turn_id="test", endpoint_id=binding.endpoint, reply_target=dict(chat_id=43, thread_id=9))
    active = dict(empty, turns=[turn])

    def post(topic, event, **extra):
        assert post_core_observation(str(root), json.dumps(dict(topic=topic, event=event, **extra))) == 1

    async def run():
        endpoint.start_async = AsyncMock()
        endpoint.stop_async = AsyncMock()
        endpoint._authorized = endpoint._polling_running = True
        action = AsyncMock()
        endpoint.application = SimpleNamespace(bot=SimpleNamespace(send_chat_action=action))
        post("runtime.snapshot", empty)
        await physical.start()
        post("turn.start", turn, state=active)
        post("turn.start", turn)
        await asyncio.sleep(0)
        await asyncio.sleep(0)
        action.assert_awaited_once_with(chat_id=43, action="typing", message_thread_id=9)
        assert endpoint._typing_owners == {"43:9": {"turn:test"}}
        second = dict(turn, turn_id="other")
        if overlap:
            post("turn.start", second, state=dict(empty, turns=[turn, second]))
            await asyncio.sleep(0)
            assert endpoint._typing_owners == {"43:9": {"turn:test", "turn:other"}}
            action.assert_awaited_once()
        remaining = dict(empty, turns=[second]) if overlap else empty
        post("turn.end", dict(turn_id="test", status=status), state=remaining)
        await asyncio.sleep(0)
        assert endpoint._typing_owners == ({"43:9": {"turn:other"}} if overlap else {})
        await physical.stop()
        assert not endpoint._typing_owners
        assert not endpoint._typing_tasks
        post("turn.start", turn, state=active)
        await asyncio.sleep(0)
        assert not endpoint._typing_owners

    asyncio.run(run())


@pytest.mark.parametrize("outcome", ["ok", "deleted", "timeout", "long"])
def test_consumed_panel_resolves_only_on_exact_terminal_route(outcome):
    from telegram.error import BadRequest

    module = load_runtime_channel_provider_module("telegram", "native_memory_cards")
    cards = module.MemoryCards()
    bot = SimpleNamespace(
        send_message=AsyncMock(return_value=SimpleNamespace(message_id=41)),
        edit_message_text=AsyncMock(side_effect={
            "ok": None, "deleted": BadRequest("Message to edit not found"), "timeout": TimeoutError(), "long": None,
        }[outcome]),
    )
    endpoint = SimpleNamespace(application=SimpleNamespace(bot=bot), endpoint=SimpleNamespace(send_policy={}),
                               _send_reply_async=AsyncMock())
    handle = ResponseHandle("tg", {"user_id": 200, "chat_id": 100, "thread_id": 7, "message_id": "41"})
    panel = module.Projection("open", "control_panel", "control_panel_test", "control_panel_test", "Panel",
                              ((module.Button("Status", "opaque"),),), ())
    asyncio.run(cards.render(endpoint, handle, panel))
    data = bot.send_message.await_args.kwargs["reply_markup"].inline_keyboard[0][0].callback_data
    assert not asyncio.run(cards.resolve_panel(endpoint, handle, "unrelated"))
    choice = cards.callback((100, 7, 200), 41, data)
    assert choice is not None
    cards.consume(choice)
    for field in ("chat_id", "thread_id", "user_id", "message_id"):
        wrong = ResponseHandle("tg", {**handle.reply_target, field: 999})
        assert not asyncio.run(cards.resolve_panel(endpoint, wrong, "unrelated"))
    bot.edit_message_text.assert_not_awaited()
    if outcome == "timeout":
        with pytest.raises(TimeoutError):
            asyncio.run(cards.resolve_panel(endpoint, handle, "Status"))
    else:
        reply = "Status" if outcome != "long" else "Status " * 900
        assert asyncio.run(cards.resolve_panel(endpoint, handle, reply))
        if outcome == "long":
            assert bot.send_message.await_count > 1
            followups = [call.kwargs for call in bot.send_message.await_args_list[1:]]
            assert all(kwargs["message_thread_id"] == 7 for kwargs in followups)
            texts = [bot.edit_message_text.await_args.kwargs["text"], *(kwargs["text"] for kwargs in followups)]
            assert "".join(texts).replace(" ", "") == "Status" * 900
    assert bot.edit_message_text.await_count == 1
    assert bot.edit_message_text.await_args.kwargs["reply_markup"] is None
    assert endpoint._send_reply_async.await_count == int(outcome == "deleted")
    assert not asyncio.run(cards.resolve_panel(endpoint, handle, "repeat"))


def test_same_actor_controls_during_telegram_generation(tmp_path):
    import time
    from tests.isolated_demo.developer.test_native_active_tools import _start_model_server, _text_reply

    requests = []
    release = tmp_path / "controls-complete"

    def respond(payload):
        requests.append(payload)
        if "SIDE_QUERY" in json.dumps(payload["messages"][-1]):
            return _text_reply("side", "SIDE_REPLY")
        (tmp_path / "main-started").touch()
        deadline = time.monotonic() + 6
        while not release.exists() and time.monotonic() < deadline:
            time.sleep(.01)
        return _text_reply("main", "MAIN_REPLY")

    server, url = _start_model_server(respond)
    try:
        root = tmp_path / "runtime"
        _endpoint_row(_seed(root, url))
        result = _installed_run(tmp_path, root, "same-actor-controls", derived=True)
        assert result.returncode == 0 and release.exists(), (result.stdout, result.stderr)
        assert len(requests) == 2
        records = [json.loads(line) for line in result.stdout.splitlines()]
        assert records[-1]["delivery_failed"] == 0
    finally:
        server.shutdown()
        server.server_close()


def test_approval_returns_before_slow_keyboard_cleanup_and_retries():
    from pal.execution.native_approval import Card, Decision

    module = load_runtime_channel_provider_module("telegram", "native_approvals")

    async def exercise():
        release = asyncio.Event()
        started = asyncio.Event()

        async def revoke(**kwargs):
            assert kwargs == dict(chat_id=100, message_id=51, reply_markup=None)
            if bot.edit_message_reply_markup.await_count == 1:
                started.set()
                await release.wait()
                raise TimeoutError()

        bot = SimpleNamespace(send_message=AsyncMock(return_value=SimpleNamespace(message_id=51)),
                              edit_message_reply_markup=AsyncMock(side_effect=revoke))
        target = dict(chat_id=100, user_id=200, message_id=12)
        endpoint = SimpleNamespace(endpoint=SimpleNamespace(endpoint_id="ep"), application=SimpleNamespace(bot=bot),
                                   _matches_binding=lambda **_: True, _build_reply_target=lambda **_: target)
        cards = module.ApprovalCards(endpoint)
        card = Card("one", "ep:100:root:200", json.dumps(target), "Allow once?", None)
        decision = asyncio.create_task(cards.present(card))
        await asyncio.sleep(0)
        button = module.PREFIX + "one:allow"
        assert cards.select(100, None, 200, 51, button)
        await asyncio.wait_for(started.wait(), 1)
        assert decision.done() and decision.result() == Decision.APPROVED
        assert not cards.select(100, None, 200, 51, button)
        release.set()
        await cards.drain()
        assert bot.edit_message_reply_markup.await_count == 2
        assert not cards.pending
    asyncio.run(exercise())


@pytest.mark.parametrize("expired", [True, False])
def test_open_approval_withdrawal_shows_no_grant(expired, monkeypatch):
    from pal.execution.native_approval import Card, Decision

    module = load_runtime_channel_provider_module("telegram", "native_approvals")
    now = 100.0
    monkeypatch.setattr(module, "time", SimpleNamespace(time=lambda: now))

    async def exercise():
        nonlocal now
        bot = SimpleNamespace(send_message=AsyncMock(return_value=SimpleNamespace(message_id=51)),
                              edit_message_text=AsyncMock())
        target = dict(chat_id=100, user_id=200, message_id=12)
        endpoint = SimpleNamespace(endpoint=SimpleNamespace(endpoint_id="ep"), application=SimpleNamespace(bot=bot),
                                   _matches_binding=lambda **_: True, _build_reply_target=lambda **_: target)
        cards = module.ApprovalCards(endpoint)
        card = Card("one", "ep:100:root:200", json.dumps(target), "Allow once?", 110.0 if expired else None)
        task = asyncio.create_task(cards.present(card))
        await asyncio.sleep(0)
        now += 3600
        if expired:
            assert not cards.select(100, None, 200, 51, module.PREFIX + "one:allow")
            assert await task == Decision.EXPIRED
        else:
            cards.close()
            assert await task == Decision.CANCELLED
        await cards.drain()
        assert not cards.pending
        assert not cards.select(100, None, 200, 51, module.PREFIX + "one:allow")
        text = bot.edit_message_text.await_args.kwargs["text"]
        assert ("expired" if expired else "cancelled") in text
        assert "No authorization was granted" in text
    asyncio.run(exercise())
