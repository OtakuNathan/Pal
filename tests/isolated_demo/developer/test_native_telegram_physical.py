from __future__ import annotations

import asyncio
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
from tests.isolated_demo.developer.test_native_python_channel import _edge_environment, _native_image_args
from tests.runtime_channel_providers import load_runtime_channel_provider_module

MODULE = "pal.channel.native_installed_provider"
VERSION = "0.3.6"


def _endpoint_row(db):
    with sqlite3.connect(db) as connection:
        connection.execute("DELETE FROM channel_endpoints")
        connection.execute("INSERT INTO channel_endpoints VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           ("telegram-fixture", "telegram", "chat_user:100:200", 1, 4096, "MarkdownV2",
                            1, 1, 0, 1, 0, json.dumps({"bot_token": "offline-fixture-bot-token"}),
                            "{}", "fixture", "fixture", None))
        return connection.execute("SELECT * FROM channel_endpoints").fetchall()


@pytest.mark.parametrize("mode", ["normal", "startup-failure", "send-failure", "cleanup-failure", "image", "image-no-vision", "attachment-refused"])
def test_actual_installed_telegram_physical(tmp_path, provider, mode):
    root = tmp_path / "runtime"
    url, seen = provider
    db = _seed(root, url)
    original = _endpoint_row(db)
    if mode == "image":
        with sqlite3.connect(db) as connection:
            connection.execute("UPDATE llm_endpoints SET supports_vision=1,input_modalities_blob=?", (json.dumps(["text", "image"]),))
    checkout = Path(__file__).resolve().parents[3]
    installed = root / "channel/providers/telegram"
    shutil.copytree(checkout / "providers/telegram", installed, ignore=shutil.ignore_patterns("__pycache__"))
    sdk = tmp_path / "sdk/telegram"
    sdk.mkdir(parents=True)
    fixture = "tests.isolated_demo.developer.telegram_physical_sdk_fixture"
    (sdk / "__init__.py").write_text(f"from {fixture} import Update, ReactionTypeEmoji\n")
    (sdk / "ext.py").write_text(f"from {fixture} import ApplicationBuilder, TypeHandler\n")
    (sdk / "request.py").write_text(f"from {fixture} import HTTPXRequest\n")
    (sdk / "error.py").write_text(f"from {fixture} import BadRequest\n")
    registry = tmp_path / "language.json"
    registry.write_text(json.dumps({
        "schema": 1, "python_executable": os.path.abspath(sys.executable),
        "search_paths": [str(sdk.parent), str(checkout / "src"), str(checkout)],
        "providers": [{"provider": "telegram", "version": VERSION, "module": MODULE, "kinds": ["telegram"]}],
    }))
    env = _edge_environment()
    env["PAL_NATIVE_TELEGRAM_FIXTURE_MODE"] = mode
    result = subprocess.run(_native_image_args(_build(), root, registry),
        capture_output=True, text=True, env=env, timeout=35)
    messages = [json.loads(line) for line in result.stdout.splitlines()]
    if mode == "startup-failure":
        assert result.returncode == 1 and not seen, (messages, result.stderr)
        assert not any(item["event"] == "ready" for item in messages)
    else:
        ready = next(item for item in messages if item["event"] == "ready")
        assert ready["channel_endpoints"] == ["telegram-fixture"]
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
            else:
                assert "Native Telegram ordinary fixture" in wire
            for private in ("offline-fixture-bot-token", "telegram-fixture", "old-opaque-callback", "unpaired", "100:11",
                            "offline-image", "private-fixture-path"):
                assert private not in wire
        sends = [item for item in messages if item["event"] == "telegram_send"]
        assert len(sends) == 3, sends
        if mode == "image-no-vision":
            assert "does not support image input" in sends[0]["text"]
        elif mode == "attachment-refused":
            assert "could not confirm acceptance" in sends[0]["text"]
        else:
            assert "answer 1" in sends[0]["text"]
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


def test_native_telegram_semantic_ingress_and_fixed_notice(tmp_path):
    root = tmp_path / "runtime"
    db = _seed(root, "http://127.0.0.1:1")
    _endpoint_row(db)
    module = load_runtime_channel_provider_module("telegram", "native_physical")
    queue = NativePhysicalQueue("telegram-fixture", lambda: None, sleep_notice=True)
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
        await endpoint._on_update(update("/caption", 1, photo=[SimpleNamespace(file_id="private-file", file_size=3)]), None)
        value = queue.take_input()
        assert value is not None
        actor, request, token, body = value
        assert body == (("text", "/caption"), ("image", "data:image/jpeg;base64,YWJj", "image/jpeg"))
        assert actor == "100:7:200" and request == "100:1"
        target = queue.route_snapshot(request, token, True)
        assert target and "private-file" not in target
        assert queue.submit((1, request, token, (("text", "first "),), 6, "preview")) == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == (1, 0, 6)
        endpoint.application.bot.send_message.assert_not_awaited()
        assert queue.submit((2, request, token, (("text", "second"), ("complete", "generation", "stop")), 7, "terminal")) == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == (2, 0, 7)
        assert endpoint.application.bot.send_message.await_args.kwargs["text"] == "first second"
        assert queue.submit_sleep_notice(3, request, target) == 0
        assert await queue.render_one(physical.render)
        assert queue.take_receipt() == (3, 0, SLEEP_NOTICE_EXTENT)
        assert "切换记忆后端" in endpoint.application.bot.send_message.await_args.kwargs["text"]
        with pytest.raises(ChannelDeliveryError):
            await physical.render(ResponseHandle("telegram-fixture", {"chat_id": "999", "user_id": "200"}),
                                  (("text", SLEEP_NOTICE_TEXT),), "maintenance")
        before = endpoint.application.bot.get_file.await_count
        await endpoint._on_update(update("caption must not pass", 2, document=SimpleNamespace(mime_type="application/pdf", file_id="doc")), None)
        assert queue.take_input() is None and endpoint.application.bot.get_file.await_count == before
        assert "could not confirm acceptance" in endpoint.application.bot.send_message.await_args.kwargs["text"]
        assert not endpoint.mailbox.has_pending() and not endpoint.status_outbox
        assert endpoint._interaction_store is None and not endpoint.data_root.exists()
        await physical.stop()

    try:
        asyncio.run(run())
    finally:
        assert queue.close()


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
