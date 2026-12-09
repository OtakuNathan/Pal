"""Offline Telegram SDK substitute; no network client or real credential."""
from __future__ import annotations

import asyncio
import json
import os
from types import SimpleNamespace


class Update:
    pass


class ReactionTypeEmoji:
    def __init__(self, emoji):
        self.emoji = emoji


class BadRequest(Exception):
    pass


class HTTPXRequest:
    def __init__(self, **kwargs):
        pass


class TypeHandler:
    def __init__(self, update_type, callback):
        assert update_type is Update
        self.callback = callback


def _event(kind, **fields):
    print(json.dumps({"event": kind, **fields}), flush=True)


class Bot:
    async def send_message(self, **kwargs):
        assert kwargs["chat_id"] == 100
        _event("telegram_send", **kwargs)
        if os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "send-failure" and "answer 1" in kwargs["text"]:
            raise OSError("offline delivery unknown")
        await asyncio.sleep(.02)

    async def get_file(self, file_id):
        assert file_id == "offline-image"
        async def download():
            return bytearray(b"abc")
        return SimpleNamespace(file_size=3, download_as_bytearray=download, file_path="private-fixture-path")

    async def set_message_reaction(self, *, chat_id, message_id, reaction):
        assert chat_id == 100
        _event("telegram_reaction", message=message_id)


class App:
    def __init__(self):
        self.bot = Bot()
        self.updater = self
        self.running = False
        self.handler = None
        self.task = None

    async def initialize(self):
        _event("telegram_initialize")
        if os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "startup-failure":
            raise OSError("offline startup refusal")

    async def start(self):
        self.running = True

    def add_handler(self, handler):
        self.handler = handler.callback

    def add_error_handler(self, handler):
        pass

    async def start_polling(self, *, drop_pending_updates, **kwargs):
        assert not drop_pending_updates
        self.task = asyncio.create_task(self._feed())

    async def _feed(self):
        async def answer(text):
            _event("telegram_callback_refused", text=text)
        def message(text, identity, user=200):
            return SimpleNamespace(text=text, message_id=identity, message_thread_id=7,
                                   chat=SimpleNamespace(id=100), from_user=SimpleNamespace(id=user))
        await asyncio.sleep(.03)
        await self.handler(SimpleNamespace(callback_query=None, effective_message=message("unpaired", 9, 999)), None)
        await self.handler(SimpleNamespace(callback_query=SimpleNamespace(
            from_user=SimpleNamespace(id=200), message=message("", 10), answer=answer,
            data="old-opaque-callback")), None)
        mode = os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE")
        first = message("Native Telegram ordinary fixture", 11)
        if mode in ("image", "image-no-vision"):
            first.text = "/caption is ordinary image text"
            first.photo = [SimpleNamespace(file_id="offline-image", file_size=3)]
        elif mode == "attachment-refused":
            first.document = SimpleNamespace(file_id="offline-document", mime_type="application/pdf")
        for item in (first, message("/status", 12), message("/quit", 13)):
            await self.handler(SimpleNamespace(callback_query=None, effective_message=item), None)

    async def stop(self):
        self.running = False
        if self.task is not None:
            self.task.cancel()
            try:
                await self.task
            except asyncio.CancelledError:
                pass

    async def shutdown(self):
        _event("telegram_shutdown")
        if os.environ.get("PAL_NATIVE_TELEGRAM_FIXTURE_MODE") == "cleanup-failure":
            raise OSError("offline cleanup refusal")


class ApplicationBuilder:
    def token(self, token):
        assert token == "offline-fixture-bot-token"
        return self

    def concurrent_updates(self, value):
        return self

    def request(self, value):
        return self

    def get_updates_request(self, value):
        return self

    def build(self):
        return App()
