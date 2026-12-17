"""Ephemeral physical keyboards for Execution. No message text is a decision."""
from __future__ import annotations

import asyncio
from dataclasses import dataclass
import io
import json
import logging
import time
from typing import TYPE_CHECKING

from pal.execution.native_approval import Card, Decision

from .endpoint import _safe_int, _deliver_interaction_segment, _telegram_text_segments

if TYPE_CHECKING:
    from .native_physical import NativeTelegramEndpoint

_LOG = logging.getLogger(__name__)
PREFIX = "pal:consent:"


@dataclass(frozen=True)
class _Keyboard:
    owner: tuple[int, int | None, int, int]
    answer: asyncio.Future[Decision]
    expires_at: float


class ApprovalCards:
    def __init__(self, endpoint: NativeTelegramEndpoint):
        self.endpoint = endpoint
        self.pending: dict[str, _Keyboard] = {}
        self.closed = False

    def close(self) -> None:
        self.closed = True
        for item in self.pending.values():
            if not item.answer.done():
                item.answer.set_result(Decision.CANCELLED)
        self.pending.clear()

    def select(self, chat: int, thread: int | None, actor: int, message: int | None, data: str) -> bool:
        if not data.startswith(PREFIX):
            return False
        token, _, button = data[len(PREFIX):].partition(":")
        item = self.pending.get(token)
        if (item is None or item.answer.done() or button not in ("allow", "deny")
                or item.owner != (chat, thread, actor, message)
                or not self.endpoint._matches_binding(chat_id=chat, user_id=actor)):
            return False
        del self.pending[token]
        if time.time() >= item.expires_at:
            item.answer.set_result(Decision.EXPIRED)
            return False
        item.answer.set_result(Decision.APPROVED if button == "allow" else Decision.DENIED)
        return True

    async def present(self, card: Card) -> Decision:
        from telegram import InlineKeyboardButton, InlineKeyboardMarkup

        endpoint = self.endpoint
        target = json.loads(card.reply_target)
        chat = _safe_int(target.get("chat_id"))
        thread = _safe_int(target.get("thread_id"))
        actor = _safe_int(target.get("user_id"))
        message = _safe_int(target.get("message_id"))
        if (self.closed or not chat or not actor or not message or endpoint.application is None
                or card.scope != f"{endpoint.endpoint.endpoint_id}:{chat}:{thread or 'root'}:{actor}"
                or target != endpoint._build_reply_target(chat_id=chat, thread_id=thread, user_id=actor, message_id=message)
                or not endpoint._matches_binding(chat_id=chat, user_id=actor)
                or card.identity in self.pending or time.time() >= card.expires_at):
            return Decision.UNAVAILABLE
        bot = endpoint.application.bot
        kwargs = {"chat_id": chat, "reply_to_message_id": message}
        if thread is not None:
            kwargs["message_thread_id"] = thread
        # The server-generated approval text carries a shell code block; render it
        # like the interaction approval cards. No model-supplied Markdown is parsed.
        text = card.text
        keyboard = InlineKeyboardMarkup([[
            InlineKeyboardButton(text=label, callback_data=PREFIX + card.identity + ":" + value)
            for label, value in (("Approve once", "allow"), ("Reject", "deny"))
        ]])
        sent = None
        if len(text.encode("utf-16-le")) <= 8000:
            segments = _telegram_text_segments(text, limit=4096)
            if len(segments) == 1:
                sent = await _deliver_interaction_segment(bot.send_message, segments[0], {
                    **kwargs, "reply_markup": keyboard, "disable_web_page_preview": True})
        if sent is None:
            with io.BytesIO(text.encode()) as document:
                details = await bot.send_document(**kwargs, document=document, filename="approval.txt")
            sent = await bot.send_message(**{**kwargs, "reply_to_message_id": details.message_id},
                text="Review the complete attached operation before approving it once.",
                parse_mode=None, reply_markup=keyboard, disable_web_page_preview=True)
        answer = asyncio.get_running_loop().create_future()
        try:
            if self.closed or time.time() >= card.expires_at:
                return Decision.CANCELLED
            self.pending[card.identity] = _Keyboard((chat, thread, actor, sent.message_id), answer, card.expires_at)
            return await answer
        finally:
            self.pending.pop(card.identity, None)
            try:
                async with asyncio.timeout(3):
                    await bot.edit_message_reply_markup(chat_id=chat, message_id=sent.message_id, reply_markup=None)
            except Exception as exc:
                _LOG.warning("Expired approval keyboard cleanup failed (%s)", type(exc).__name__)
