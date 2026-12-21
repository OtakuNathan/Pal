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
    expires_at: float | None


class ApprovalCards:
    def __init__(self, endpoint: NativeTelegramEndpoint):
        self.endpoint = endpoint
        self.pending: dict[str, _Keyboard] = {}
        self.closed = False
        self.cleanups: set[asyncio.Task[None]] = set()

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
        if item.expires_at is not None and time.time() >= item.expires_at:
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
                or card.identity in self.pending or (card.expires_at is not None and time.time() >= card.expires_at)):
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
        decision = Decision.CANCELLED
        try:
            if self.closed:
                return decision
            if card.expires_at is not None and time.time() >= card.expires_at:
                decision = Decision.EXPIRED
            else:
                self.pending[card.identity] = _Keyboard((chat, thread, actor, sent.message_id), answer, card.expires_at)
                decision = await answer
            return decision
        finally:
            self.pending.pop(card.identity, None)
            # Revoke locally before returning the decision. Telegram latency
            # must never consume the remaining authorization window.
            notice = None
            if decision in (Decision.CANCELLED, Decision.EXPIRED):
                expired = decision is Decision.EXPIRED or (card.expires_at is not None and time.time() >= card.expires_at)
                notice = "Approval expired." if expired else "Approval cancelled."
            task = asyncio.create_task(self._revoke(bot, chat, sent.message_id, notice))
            self.cleanups.add(task)
            task.add_done_callback(self.cleanups.discard)

    async def drain(self) -> None:
        # Let presenters woken by close() enqueue their final cleanup.
        await asyncio.sleep(0)
        if self.cleanups:
            _, pending = await asyncio.wait(tuple(self.cleanups), timeout=1)
            for task in pending:
                task.cancel()
            if pending:
                await asyncio.gather(*pending, return_exceptions=True)
                _LOG.warning("Telegram approval cleanup interrupted on shutdown (%d)", len(pending))

    async def _revoke(self, bot, chat: int, message: int, notice: str | None) -> None:
        from telegram.error import BadRequest

        for attempt in range(3):
            try:
                async with asyncio.timeout(3):
                    if notice:
                        await bot.edit_message_text(chat_id=chat, message_id=message, reply_markup=None,
                                                    text=notice + " No authorization was granted.", parse_mode=None)
                    else:
                        await bot.edit_message_reply_markup(chat_id=chat, message_id=message, reply_markup=None)
                return
            except BadRequest as exc:
                # A previous edit may have succeeded despite a lost response.
                if not any(reason in str(exc).lower() for reason in ("message is not modified", "message to edit not found")):
                    _LOG.warning("Telegram approval cleanup rejected (BadRequest)")
                return
            except Exception as exc:
                _LOG.warning("Telegram approval cleanup failed (attempt %d, %s)", attempt + 1, type(exc).__name__)
                if self.closed or attempt == 2:
                    return
                delay = getattr(exc, "retry_after", None)
                if hasattr(delay, "total_seconds"):
                    delay = delay.total_seconds()
                if delay is not None and (not isinstance(delay, (int, float)) or delay > 10):
                    return
                await asyncio.sleep(max(0.25 * 2**attempt, delay or 0))
