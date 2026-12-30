"""Physical projections of Native Memory and human control cards.

The C++ owners resolve the exact Memory review, model/reset confirmation
or menu permit. Telegram retains ephemeral UI message identities and opaque tokens,
never model settings, decision arguments or authority for other domains.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import io
import hashlib
import json
import secrets
from typing import Any, Literal, TYPE_CHECKING, cast

from pal.channel.native_physical_queue import CacheNoticeShow, NativeInteraction, valid_cache_projection
from pal.shared.agent_io import ChannelDeliveryError, ResponseHandle

from .endpoint import (
    _deliver_interaction_segment, _safe_int, _telegram_interaction_target_is_stale,
    _telegram_message_is_not_modified, _telegram_text_segments,
)

if TYPE_CHECKING:
    from .native_physical import NativeTelegramEndpoint

_SCOPE = tuple[int, int | None, int]
_PROMPT = "Pal Memory review: reply to this message to replace the value."
_TASK_PROMPT = "Pal Bunshin: reply to this message with "
_TASK_KINDS = ("bunshin_approval", "bunshin_architecture_review", "bunshin_clarification", "skill_review", "skill_review_full", "skill_review_diff")
_MAX_CARDS = 64
_MAX_PROJECTION = 1024 * 1024
_MAX_BUTTONS = 512
Mode = Literal["open", "update", "resolve"]
CardKind = Literal["memory_candidate_approval", "model_switch_confirmation", "cache_warm_deadline", "reset_confirmation", "model_menu", "control_panel", "bunshin_approval", "bunshin_architecture_review", "bunshin_clarification", "skill_review", "skill_review_full", "skill_review_diff"]


def _bad() -> ChannelDeliveryError:
    return ChannelDeliveryError("Native interaction card presentation refused.", permanent=True, reason="native_memory_card")


def _text(value: Any, limit: int = _MAX_PROJECTION) -> str:
    if not isinstance(value, str) or "\0" in value or len(value.encode("utf-8")) > limit:
        raise _bad()
    return value


def _identity(value: Any) -> str:
    result = _text(value, 256)
    if not result:
        raise _bad()
    return result


@dataclass(frozen=True, slots=True)
class Button:
    label: str
    token: str


@dataclass(frozen=True, slots=True)
class Input:
    label: str
    value: str
    token: str


@dataclass(frozen=True, slots=True)
class Projection:
    mode: Mode
    kind: CardKind
    identity: str
    revision: str
    details: str
    rows: tuple[tuple[Button, ...], ...]
    inputs: tuple[Input, ...]


def parse_projection(mode: str, raw: str) -> Projection:
    if mode not in ("open", "update", "resolve") or len(raw.encode("utf-8")) > _MAX_PROJECTION:
        raise _bad()
    try:
        value = json.loads(raw)
    except ValueError:
        raise _bad() from None
    if (not isinstance(value, dict)
            or value.get("interaction_kind") not in (*_TASK_KINDS, "memory_candidate_approval", "model_switch_confirmation", "reset_confirmation", "model_menu", "control_panel")
            or set(value) != {"interaction_id", "interaction_kind", "text", "revision", "expires_at", "buttons", "items", "inputs"}
            or value["expires_at"] is not None):
        raise _bad()
    identity, revision = _identity(value["interaction_id"]), _identity(value["revision"])
    kind = cast(CardKind, value["interaction_kind"])
    if (kind in _TASK_KINDS) != identity.startswith("task_card_"):
        raise _bad()
    if kind in _TASK_KINDS and (mode == "update" or value["items"] != []):
        raise _bad()
    if kind == "model_switch_confirmation":
        if (mode != "open" or not identity.startswith("model_switch_") or revision != identity
                or value["items"] != [] or value["inputs"] != []):
            raise _bad()
    if kind == "reset_confirmation":
        if (mode != "open" or not identity.startswith("reset_") or not revision.startswith("reset_card_")
                or value["items"] != [] or value["inputs"] != []):
            raise _bad()
    if kind == "model_menu":
        if (mode != "open" or not identity.startswith("model_menu_") or revision != identity
                or value["items"] != [] or value["inputs"] != []):
            raise _bad()
    if kind == "control_panel":
        if (mode != "open" or not identity.startswith("control_panel_") or revision != identity
                or value["items"] != [] or value["inputs"] != []):
            raise _bad()
    details = [_text(value["text"])]
    rows: list[tuple[Button, ...]] = []
    tokens: set[str] = set()

    def button(item: Any) -> Button:
        if not isinstance(item, dict) or set(item) != {"label", "token"}:
            raise _bad()
        token = _identity(item["token"])
        if kind in _TASK_KINDS and not token.startswith("task_action_"):
            raise _bad()
        label = _text(item["label"], 256)
        if not label or token in tokens or len(tokens) >= _MAX_BUTTONS:
            raise _bad()
        tokens.add(token)
        return Button(label, token)

    def append_rows(raw_rows: Any) -> None:
        if not isinstance(raw_rows, list):
            raise _bad()
        for row in raw_rows:
            if not isinstance(row, list) or not 0 < len(row) <= 8:
                raise _bad()
            rows.append(tuple(button(item) for item in row))

    append_rows(value["buttons"])
    if not isinstance(value["items"], list) or not isinstance(value["inputs"], list):
        raise _bad()
    for item in value["items"]:
        if not isinstance(item, dict) or set(item) != {"item_id", "title", "text", "state", "buttons"}:
            raise _bad()
        _identity(item["item_id"])
        details.append(f'{_text(item["title"])} · {_text(item["state"])}\n{_text(item["text"])}')
        append_rows(item["buttons"])
    inputs = []
    if len(value["inputs"]) > 1:
        raise _bad()
    for item in value["inputs"]:
        if (not isinstance(item, dict) or set(item) != {"input_id", "label", "value", "submit", "multiline"}
                or item["input_id"] != "value" or item["multiline"] is not True):
            raise _bad()
        inputs.append(Input(_text(item["label"], 256), _text(item["value"]), button(item["submit"]).token))
    if kind == "model_switch_confirmation" and (
        len(rows) not in (1, 2) or any(len(row) != 1 for row in rows) or inputs
        or (len(rows) == 2 and (rows[0][0].label not in ("Confirm switch", "Compact and switch")
                                or rows[1][0].label != "Back to models"))
    ):
        raise _bad()
    if kind == "reset_confirmation" and (len(rows) != 2 or any(len(row) != 1 for row in rows)
                                          or [row[0].label for row in rows] != ["Confirm Reset", "Cancel"] or inputs
                                          or revision != "reset_card_" + rows[0][0].token):
        raise _bad()
    if kind in ("model_menu", "control_panel") and (not 0 < len(rows) <= 128 or any(len(row) != 1 for row in rows) or inputs):
        raise _bad()
    if mode == "resolve" and tokens:
        raise _bad()
    if mode != "resolve" and not tokens and kind not in ("skill_review_full", "skill_review_diff"):
        raise _bad()
    body = "\n\n".join(details)
    _text(body)
    return Projection(cast(Mode, mode), kind, identity, revision, body, tuple(rows), tuple(inputs))


@dataclass(slots=True)
class Card:
    scope: _SCOPE
    identity: str
    revision: str
    kind: CardKind
    keyboards: dict[int, dict[str, str]] = field(default_factory=dict)
    prompts: dict[int, str] = field(default_factory=dict)
    selectable: bool = True
    publication_unknown: bool = False
    inline: bool = False
    switch_back: str | None = None


@dataclass(frozen=True, slots=True)
class Selection:
    card: Card
    body: NativeInteraction

    @property
    def switch_back(self) -> bool:
        return self.card.switch_back is not None and self.body[2] == self.card.switch_back


def scope_of(handle: ResponseHandle) -> _SCOPE:
    target = handle.reply_target
    chat, user = _safe_int(target.get("chat_id")), _safe_int(target.get("user_id"))
    if chat is None or user is None:
        raise _bad()
    return (chat, _safe_int(target.get("thread_id")), user)


class MemoryCards:
    """One endpoint lane's ephemeral presentation ownership."""

    def __init__(self) -> None:
        self._cards: dict[tuple[_SCOPE, str], Card] = {}

    def callback(self, scope: _SCOPE, message_id: int | None, data: Any) -> Selection | None:
        if not isinstance(data, str) or not data.startswith(("mr1:", "mc1:", "cr1:", "rr1:", "mm1:", "cp1:", "tc1:")) or message_id is None:
            return None
        for card in self._cards.values():
            if card.scope == scope and card.selectable:
                token = card.keyboards.get(message_id, {}).get(data)
                if token is not None:
                    tag: Literal["interaction", "model_confirmation", "cache_notice", "reset_confirmation", "model_menu", "control_panel"] = (
                        "model_confirmation" if card.kind == "model_switch_confirmation"
                        else "cache_notice" if card.kind == "cache_warm_deadline"
                        else "reset_confirmation" if card.kind == "reset_confirmation"
                        else "model_menu" if card.kind == "model_menu" else "control_panel" if card.kind == "control_panel" else "interaction")
                    return Selection(card, (tag, card.identity, token, None))
        return None

    @staticmethod
    def task_prompt(message: Any) -> bool:
        return str(getattr(getattr(message, "reply_to_message", None), "text", "") or "").startswith(_TASK_PROMPT)

    def input(self, scope: _SCOPE, message: Any) -> tuple[bool, Selection | None]:
        replied = getattr(message, "reply_to_message", None)
        if replied is None:
            return False, None
        identity = _safe_int(getattr(replied, "message_id", None))
        if identity is not None:
            for card in self._cards.values():
                if card.scope[0] != scope[0] or identity not in card.prompts:
                    continue
                value = getattr(message, "text", None)
                if card.scope != scope or not card.selectable or not isinstance(value, str) or "\0" in value or len(value.encode("utf-8")) > _MAX_PROJECTION:
                    return True, None
                return True, Selection(card, ("interaction", card.identity, card.prompts[identity], value))
        # A stale prompt on a replaced/retired mount must not turn its
        # correction text into an ordinary model message.
        return str(getattr(replied, "text", "") or "").startswith((_PROMPT, _TASK_PROMPT)), None

    def consume(self, selection: Selection) -> None:
        card = selection.card
        if self._cards.get((card.scope, card.identity)) is card:
            card.selectable = False
            # A submitted switch owns its message until its physical receipt
            # is edited. Never reuse that message for a subsequent menu.
            if card.kind == "bunshin_approval" or (card.kind == "model_switch_confirmation" and not selection.switch_back):
                self._cards.pop((card.scope, card.identity))

    def clear(self) -> None:
        self._cards.clear()

    async def resolve_panel(self, endpoint: NativeTelegramEndpoint, handle: ResponseHandle, text: str) -> bool:
        """Replace the consumed panel only when its terminal reply arrives."""
        message_id = _safe_int(handle.reply_target.get("message_id"))
        if message_id is None or not self._cards or _safe_int(handle.reply_target.get("user_id")) is None:
            return False
        scope = scope_of(handle)
        card = next((item for item in self._cards.values()
                     if item.kind == "control_panel" and not item.selectable
                     and item.scope == scope and message_id in item.keyboards), None)
        if card is None:
            return False
        if endpoint.application is None:
            raise _bad()
        # Detach before SDK I/O. A later /control must not reuse this result.
        self._cards.pop((scope, card.identity))
        bot = endpoint.application.bot
        limit = int(endpoint.endpoint.send_policy.get("max_message_chars") or 4096)
        segments = _telegram_text_segments(text, limit=limit)
        from telegram.error import BadRequest

        for target in card.keyboards:
            kwargs = dict(chat_id=scope[0], message_id=target, reply_markup=None)
            try:
                if target == message_id and segments:
                    await _deliver_interaction_segment(bot.edit_message_text, segments[0], kwargs)
                else:
                    await bot.edit_message_reply_markup(**kwargs)
            except BadRequest as error:
                if _telegram_message_is_not_modified(error):
                    continue
                if not _telegram_interaction_target_is_stale(error):
                    raise
                if target == message_id:
                    await endpoint._send_reply_async(handle, text)
                    segments = []
        for segment in segments[1:]:
            kwargs = {"chat_id": scope[0]}
            if scope[1] is not None:
                kwargs["message_thread_id"] = scope[1]
            await _deliver_interaction_segment(bot.send_message, segment, kwargs)
        return True

    async def cache_notice(self, endpoint: NativeTelegramEndpoint, handle: ResponseHandle, projection: CacheNoticeShow) -> None:
        if endpoint.application is None or not valid_cache_projection(projection):
            raise _bad()
        from telegram import InlineKeyboardButton, InlineKeyboardMarkup

        _, identity, compact, dismiss, disable, tokens, remaining, reason = projection
        scope = scope_of(handle)
        key = (scope, identity)
        if key in self._cards or len(self._cards) >= _MAX_CARDS:
            raise _bad()
        minutes = max(1, (remaining + 59) // 60)
        text = (f"The conversation of approximately {tokens:,} tokens is approaching its estimated cache deadline, "
                f"with about {minutes} minutes remaining. Compact if needed. "
                "This estimate is based on response completion time and the cache policy; cache reuse is not guaranteed.")
        reasons = {
            "reasoning_removed": "The provider removed replayed reasoning.",
            "renewal_not_confirmed": "The heartbeat did not confirm a warm-cache renewal.",
            "no_eligible_keepalive_anchor": "There is no eligible cache anchor to renew.",
        }
        if reason != "none":
            text = f"Keep-alive stopped. {reasons[reason]} Falling back to manual Compact.\n\n{text}"
        mapping = {"cr1:" + secrets.token_urlsafe(12): token for token in (compact, dismiss, disable)}
        if len(mapping) != 3:
            raise _bad()
        labels = ("Compact now", "Dismiss this reminder", "Disable reminders")
        buttons = [InlineKeyboardButton(text=label, callback_data=data) for label, data in zip(labels, mapping, strict=True)]
        kwargs: dict[str, Any] = {"chat_id": scope[0]}
        if scope[1] is not None:
            kwargs["message_thread_id"] = scope[1]
        # Retain the exact provisional physical obligation BEFORE SDK
        # submission. A lost receipt cannot publish a usable keyboard or be
        # silently reported as absent on withdrawal.
        card = Card(scope, identity, identity, "cache_warm_deadline", selectable=False, publication_unknown=True)
        self._cards[key] = card
        sent = await endpoint.application.bot.send_message(**kwargs, text=text,
            reply_markup=InlineKeyboardMarkup([[buttons[0]], buttons[1:]]))
        message_id = _safe_int(getattr(sent, "message_id", None))
        if message_id is None or message_id <= 0:
            raise _bad()
        card.keyboards[message_id] = mapping
        card.publication_unknown = False
        card.selectable = True

    async def withdraw_cache_notice(self, endpoint: NativeTelegramEndpoint, handle: ResponseHandle, identity: str) -> None:
        scope = scope_of(handle)
        key = (scope, identity)
        card = self._cards.get(key)
        if card is None or card.kind != "cache_warm_deadline" or endpoint.application is None:
            raise _bad()
        card.selectable = False
        if card.publication_unknown:
            raise _bad()
        for message_id in card.keyboards:
            await endpoint.application.bot.edit_message_reply_markup(chat_id=scope[0], message_id=message_id, reply_markup=None)
        self._cards.pop(key)

    async def render(self, endpoint: NativeTelegramEndpoint, handle: ResponseHandle, projection: Projection) -> None:
        if endpoint.application is None:
            raise _bad()
        from telegram import InlineKeyboardButton, InlineKeyboardMarkup, ForceReply

        scope = scope_of(handle)
        key = (scope, projection.identity)
        limit = min(max(int(endpoint.endpoint.send_policy.get("max_message_chars") or 4096), 1), 4096)
        panels = ("model_menu", "model_switch_confirmation", "control_panel")
        memory_review = projection.kind == "memory_candidate_approval"
        segments = []
        if ((projection.kind in panels or (memory_review and (projection.rows or projection.mode == "resolve")))
                and sum(map(len, projection.rows)) <= 96
                and len(projection.details.encode("utf-16-le")) // 2 <= limit):
            segments = _telegram_text_segments(projection.details, limit=limit)
        inline = len(segments) == 1
        edit_id = None
        retired = [key]
        if projection.kind in ("model_switch_confirmation", "reset_confirmation", "model_menu", "control_panel"):
            related = (("model_switch_confirmation", "model_menu", "control_panel", "reset_confirmation")
                       if projection.kind == "control_panel"
                       else ("model_switch_confirmation", "model_menu", "control_panel")
                       if projection.kind in ("model_switch_confirmation", "model_menu")
                       else ("reset_confirmation", "control_panel"))
            retired.extend(old_key for old_key, old in self._cards.items()
                           if old_key != key and old.scope == scope and old.kind in related)
        for old_key in retired:
            previous = self._cards.pop(old_key, None)
            if previous is not None:
                previous.selectable = False
                for message_id in previous.keyboards:
                    # Unlike panel navigation, a Memory review can only reuse
                    # its own batch's inline message on update or resolve.
                    reuse = not memory_review or (
                        previous.kind == projection.kind and projection.mode != "open")
                    if inline and previous.inline and edit_id is None and reuse:
                        edit_id = message_id
                        continue
                    await endpoint.application.bot.edit_message_reply_markup(chat_id=scope[0], message_id=message_id, reply_markup=None)
        if projection.mode != "resolve" and len(self._cards) >= _MAX_CARDS:
            raise _bad()
        kwargs: dict[str, Any] = {"chat_id": scope[0]}
        if scope[1] is not None:
            kwargs["message_thread_id"] = scope[1]
        task = projection.kind in _TASK_KINDS

        async def send_details(text: str) -> None:
            if len(text.encode("utf-16-le")) // 2 > limit:
                # Like the legacy provider, send one intact UTF-8 document
                # rather than splitting a long review into many messages.
                with io.BytesIO(text.encode("utf-8")) as data:
                    await endpoint.application.bot.send_document(**kwargs, document=data, filename=("bunshin.md" if task else "memory-review.md" if projection.kind == "memory_candidate_approval" else "reset-confirmation.md" if projection.kind == "reset_confirmation" else "model-menu.md" if projection.kind == "model_menu" else "control-panel.md" if projection.kind == "control_panel" else "model-switch.md"))
            else:
                await endpoint._send_reply_async(handle, text)

        # Architecture markdown may already have been delivered as a
        # pinned attachment on this topic immediately before the keyboard.
        delivered = None
        if projection.kind == "bunshin_architecture_review" and projection.mode == "open":
            digest = hashlib.sha256(projection.details.encode()).hexdigest()
            delivered = endpoint._delivered_details.get((endpoint._typing_key(handle), digest))
        async def edit_inline(markup: Any) -> bool:
            if edit_id is None:
                return False
            try:
                await _deliver_interaction_segment(
                    endpoint.application.bot.edit_message_text, segments[0],
                    dict(chat_id=scope[0], message_id=edit_id, reply_markup=markup),
                )
            except Exception as error:
                # An unknown outcome must never cause a second send.
                from telegram.error import BadRequest
                if not isinstance(error, BadRequest) or not _telegram_interaction_target_is_stale(error):
                    raise
                return False
            return True

        if projection.mode == "resolve":
            if not await edit_inline(None):
                await send_details(projection.details)
            return
        if not delivered and not inline:
            await send_details(projection.details)
        card = Card(scope, projection.identity, projection.revision, projection.kind)
        if projection.kind == "model_switch_confirmation" and len(projection.rows) == 2:
            card.switch_back = projection.rows[1][0].token
        rows: list[list[Any]] = []
        mapping: dict[str, str] = {}

        async def send_keyboard() -> None:
            if inline:
                # Only change layout. Callback authority stays with the exact
                # tokens and rows published by the resident.
                layout = rows
                # The current model groups levels by three. A candidate
                # model has no active level and keeps one choice per row.
                if (projection.kind == "model_menu" and projection.details.startswith("# Thinking level")
                        and any(row[0].label.startswith("[active] ") for row in projection.rows)):
                    choices = [row[0] for row in rows[:-1]]
                    layout = [choices[i:i + 3] for i in range(0, len(choices), 3)] + [rows[-1]]
                markup = InlineKeyboardMarkup(layout)
                if edit_id is not None and await edit_inline(markup):
                    card.inline = True
                    card.keyboards[edit_id] = dict(mapping)
                    return
                sent = await _deliver_interaction_segment(
                    endpoint.application.bot.send_message, segments[0], dict(kwargs, reply_markup=markup),
                )
                message_id = _safe_int(sent.message_id)
                if message_id is None or message_id <= 0:
                    raise _bad()
                card.inline = True
                card.keyboards[message_id] = dict(mapping)
                return
            sent = await endpoint.application.bot.send_message(**kwargs, text="Bunshin actions" if task else "Memory review actions" if projection.kind == "memory_candidate_approval" else "Reset confirmation" if projection.kind == "reset_confirmation" else "Model selection" if projection.kind == "model_menu" else "Pal Control Panel" if projection.kind == "control_panel" else "Model switch confirmation",
                                                                       reply_markup=InlineKeyboardMarkup(rows))
            message_id = _safe_int(getattr(sent, "message_id", None))
            if message_id is None or message_id <= 0 or message_id in card.keyboards:
                raise _bad()
            card.keyboards[message_id] = dict(mapping)
            rows.clear()
            mapping.clear()

        for row in projection.rows:
            if len(mapping) + len(row) > 96:
                await send_keyboard()
            rendered = []
            for item in row:
                opaque = ("tc1:" if task else "mr1:" if projection.kind == "memory_candidate_approval" else "rr1:" if projection.kind == "reset_confirmation" else "mm1:" if projection.kind == "model_menu" else "cp1:" if projection.kind == "control_panel" else "mc1:") + secrets.token_urlsafe(12)
                if opaque in mapping:
                    raise _bad()
                mapping[opaque] = item.token
                label = item.label
                if projection.kind == "model_menu" and label.startswith("[active] "):
                    label = "> " + label.removeprefix("[active] ")
                rendered.append(InlineKeyboardButton(text=label, callback_data=opaque))
            rows.append(rendered)
        if rows:
            await send_keyboard()
        for input_spec in projection.inputs:
            prompt = _PROMPT
            if task:
                prompt = _TASK_PROMPT + ("edit instructions." if projection.kind == "bunshin_architecture_review" else "your answer.")
            else:
                await send_details(f"Current value for {input_spec.label}:\n{input_spec.value}")
            sent = await endpoint.application.bot.send_message(**kwargs, text=prompt, reply_markup=ForceReply(selective=True))
            prompt_id = _safe_int(getattr(sent, "message_id", None))
            if prompt_id is None or prompt_id <= 0 or prompt_id in card.keyboards or prompt_id in card.prompts:
                raise _bad()
            card.prompts[prompt_id] = input_spec.token
        # Publish only after all physical presentation effects joined.
        self._cards[key] = card
