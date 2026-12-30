"""Native human-channel contribution for the installed Telegram package.

The provider owns pairing, SDK polling and actual presentation. The
Resident owns slash routing and turn execution. No legacy control or
approval handler is invoked by this contribution; Native cards are only physical projections.
"""
from __future__ import annotations

import asyncio
import base64
import hashlib
import json
from pathlib import Path
import logging
import re
from typing import Any, Awaitable, Callable, cast

from pal.channel.artifact_ingress import FileReceipt, ingest
from pal.channel.native_endpoint_adapter import NativeEndpointAdapter
from pal.channel.tool_echo import BaseToolRenderer, ToolEcho
from pal.channel.native_endpoint_record import read_physical_endpoint
from pal.channel.native_physical_provider import CommandMenu, IngressOffer, PhysicalBinding, PhysicalProvider, PhysicalRegistration
from pal.channel.native_physical_queue import CacheHotResult, CacheNoticeShow, NativeBody, NativeFrame, NativeHumanPart, SLEEP_NOTICE_TEXT, TaskRouteRefused, valid_cache_projection
from pal.execution.native_approval import attach_presenter
from pal.execution.native_tool_facet import IncomingArtifact, channel_artifact_receiver
from pal.foundation import AttachmentSpec, EventEnvelope
from pal.shared.agent_io import ChannelDeliveryError, ChannelEnvelope, ChannelMessage, ChannelStreamUpdate, ResponseHandle
from pal.shared.enums import ChannelStreamUpdateKind, EventKind, LLMFinishReason, SourceKind

from .endpoint import TelegramChannelEndpoint, TelegramChannelEndpointFactory, _safe_int
from .native_approvals import ApprovalCards, PREFIX
from .native_memory_cards import MemoryCards, Projection, Selection, parse_projection, scope_of

_LOG = logging.getLogger(__name__)
_VERSION = "0.3.25"
_MAX_TEXT = 1024 * 1024
_MAX_BODY = 16 * 1024 * 1024
_MAX_FILE_BYTES = 20 * 1024 * 1024
_READ_BACKOFF = (0.5, 1.5)
_FILE_ERRORS = {
    "native_file_lookup": "Pal could not get the attachment details from Telegram. Please resend the attachment.",
    "native_image_limit": "Pal could not verify the image size or it is too large. Please resend a smaller image.",
    "native_file_owner": "Pal cannot receive files while the Artifact plugin is unavailable. Check the plugin and resend the file.",
    "native_file_limit": "Pal cannot download this attachment. Send a file of at most 20 MiB.",
    "native_file_download": "Pal could not download the complete attachment. Please resend the file.",
    "native_file_store": "Pal could not store this attachment. Check storage and the Artifact plugin before resending.",
}
_MAX_IMAGE_BYTES = 12 * 1024 * 1024 - 1024


def _rejected(reason: str) -> ChannelDeliveryError:
    return ChannelDeliveryError("Native Telegram presentation refused.", permanent=True, reason=reason)


async def _read_attachment(stage: str, read: Callable[[], Awaitable[Any]]) -> Any:
    # Only Telegram reads are repeatable. Never wrap ingestion, queue offers or replies.
    for attempt in range(1, len(_READ_BACKOFF) + 2):
        try:
            return await read()
        except Exception as error:
            from telegram.error import BadRequest, NetworkError

            transient = isinstance(error, (NetworkError, TimeoutError, ConnectionError)) and not isinstance(error, BadRequest)
            retry = transient and attempt <= len(_READ_BACKOFF)
            _LOG.warning("Telegram attachment stage=%s attempt=%d error=%s retry=%s",
                         stage, attempt, type(error).__name__, retry)
            if not retry:
                raise _rejected("native_file_lookup" if stage == "get_file" else "native_file_download") from error
        await asyncio.sleep(_READ_BACKOFF[attempt - 1])


class NativeTelegramEndpoint(TelegramChannelEndpoint):
    peer_call = None
    """Physical-only ingress using the existing authenticated SDK lane."""

    _native_cleanup_failed = False

    def __post_init__(self) -> None:
        # The factory supplies the exact binding and data-root values.
        # Do not initialize the legacy durable interaction store.
        if self.data_root is None or self.runtime_root is None:
            raise ValueError("Telegram physical endpoint root unavailable")
        self.memory_cards = MemoryCards()
        self.approval_cards = ApprovalCards(self)

    async def _expire_persisted_cache_deadlines_async(self) -> None:
        # These projections belong to the old control composition. Do not
        # replay or mutate them from the new physical-only owner.
        return

    async def _shutdown_application(self, app: Any) -> None:
        updater = getattr(app, "updater", None)
        await self._shutdown_step("updater.stop", getattr(updater, "stop", None),
                                  enabled=bool(updater is not None and updater.running))
        await self._shutdown_step("app.stop", getattr(app, "stop", None),
                                  enabled=bool(getattr(app, "running", False)))
        await self._shutdown_step("app.shutdown", getattr(app, "shutdown", None), enabled=True)

    async def _shutdown_step(self, name: str, call: Any, *, enabled: bool) -> None:
        if not enabled or call is None:
            return
        try:
            await asyncio.wait_for(call(), timeout=max(0.1, float(self._application_shutdown_timeout_seconds)))
        except Exception as error:
            self._native_cleanup_failed = True
            _LOG.error("Telegram physical cleanup refused: %s (%s)", name, type(error).__name__)

    async def _sleep_before_reconnect(self) -> None:
        if self._native_cleanup_failed:
            if self._stop_event is not None:
                self._stop_event.set()
            return
        await super()._sleep_before_reconnect()

    async def _native_image(self, item: Any, media_type: str) -> NativeHumanPart:
        declared = _safe_int(getattr(item, "file_size", None))
        file_id = str(getattr(item, "file_id", "") or "")
        if (not file_id or len(media_type) > 128 or re.fullmatch(r"image/[A-Za-z0-9!#$&^_.+-]+", media_type) is None or not self.application
                or (declared is not None and not 0 < declared <= _MAX_IMAGE_BYTES)):
            raise _rejected("native_image_unavailable")
        image = await _read_attachment("get_file", lambda: self.application.bot.get_file(file_id))
        actual = _safe_int(getattr(image, "file_size", None))
        if (declared is None and actual is None) or (actual is not None and not 0 < actual <= _MAX_IMAGE_BYTES):
            raise _rejected("native_image_limit")
        raw = await _read_attachment("download", image.download_as_bytearray)
        if not 0 < len(raw) <= _MAX_IMAGE_BYTES:
            raise _rejected("native_image_limit")
        if len(raw) != (actual if actual is not None else declared):
            raise _rejected("native_file_download")
        # Only inline semantic bytes cross the Native boundary. Never
        # expose SDK file paths, bot tokens or provider attachment URLs.
        encoded = base64.b64encode(raw).decode("ascii")
        return ("image", f"data:{media_type};base64,{encoded}", media_type)

    async def _native_file(self, item: Any, fallback: str) -> IncomingArtifact | FileReceipt:
        receive = None if self.peer_call else channel_artifact_receiver(str(self.runtime_root))
        if self.peer_call is None and receive is None:
            raise _rejected("native_file_owner")
        declared = _safe_int(getattr(item, "file_size", None))
        if declared is not None and not 0 <= declared <= _MAX_FILE_BYTES:
            raise _rejected("native_file_limit")
        file_id = getattr(item, "file_id", None)
        if not file_id or not self.application:
            raise _rejected("native_file_download")
        try:
            remote = await _read_attachment("get_file", lambda: self.application.bot.get_file(file_id))
            actual = _safe_int(getattr(remote, "file_size", None))
            size = actual if actual is not None else declared
            if size is None or (declared is not None and declared != size):
                raise _rejected("native_file_download")
            if not 0 <= size <= _MAX_FILE_BYTES:
                raise _rejected("native_file_limit")
            data = await _read_attachment("download", remote.download_as_bytearray)
            if len(data) != size:
                raise _rejected("native_file_download")
        except ChannelDeliveryError:
            raise
        except Exception as exc:
            raise _rejected("native_file_download") from exc
        name = str(getattr(item, "file_name", "") or fallback)
        mime = str(getattr(item, "mime_type", "") or "")
        if not re.fullmatch(r"[a-zA-Z0-9.+_-]+/[a-zA-Z0-9.+_-]+", mime) or len(mime) > 128:
            mime = ""
        work = (ingest(self.peer_call, name, mime, bytes(data)) if self.peer_call is not None
                else asyncio.to_thread(receive, "telegram", name, mime, bytes(data)))
        task = asyncio.create_task(work)
        try:
            return await asyncio.shield(task)
        except asyncio.CancelledError:
            # A thread already copying the file cannot be cancelled.
            try:
                await self._abort_file(await task)
            except Exception as error:
                _LOG.error("Cancelled Telegram attachment import failed: %s", type(error).__name__)
            raise
        except Exception as exc:
            raise _rejected("native_file_store") from exc

    async def _abort_file(self, artifact: IncomingArtifact | FileReceipt) -> None:
        try:
            retired = (await artifact.settle(False) if isinstance(artifact, FileReceipt)
                       else await asyncio.to_thread(artifact.abort))
            if not retired:
                _LOG.error("Telegram attachment retirement pending")
        except Exception as error:
            _LOG.error("Telegram attachment retirement failed: %s", type(error).__name__)

    async def _native_body(self, message: Any) -> tuple[NativeBody, IncomingArtifact | FileReceipt | None]:
        text = str(getattr(message, "text", None) or getattr(message, "caption", None) or "")
        if len(text.encode("utf-8")) > _MAX_TEXT or "\0" in text:
            raise _rejected("native_text_limit")
        document = getattr(message, "document", None)
        photos = getattr(message, "photo", None) or []
        images: list[NativeHumanPart] = []
        # Telegram also populates document for animations. Consume it just once.
        media_type = str(getattr(document, "mime_type", "") or "")
        if document is not None and media_type.startswith("image/"):
            images.append(await self._native_image(document, media_type))
        else:
            for kind, fallback in (("document", "document.bin"), ("audio", "audio.bin"), ("voice", "voice.ogg"),
                                   ("video", "video.mp4"), ("video_note", "video.mp4"), ("animation", "animation.bin"),
                                   ("sticker", "sticker.bin")):
                item = getattr(message, kind, None)
                if item is None:
                    continue
                if len(text.encode("utf-8")) > _MAX_TEXT - 1024:
                    raise _rejected("native_text_limit")
                artifact = await self._native_file(item, fallback)
                # Prefix the caption so a slash in a file caption stays user data.
                notice = (f"Attachment: {artifact.file_name} ({artifact.size_bytes} bytes). "
                          f'Use inspect_artifact_info(artifact_id="{artifact.artifact_id}") for local paths, '
                          "then read_file for text.")
                return notice + ("\n" + text if text else ""), artifact
        if photos:
            images.append(await self._native_image(photos[-1], "image/jpeg"))
        if not images:
            if not text:
                raise _rejected("native_empty_message")
            return text, None
        parts: list[NativeHumanPart] = [("text", text)] if text else []
        parts.extend(images)
        if sum(len(value.encode("utf-8")) for part in parts for value in part[1:]) > _MAX_BODY:
            raise _rejected("native_image_limit")
        return tuple(parts), None

    async def _on_update(self, update: Any, context: Any) -> None:
        _ = context
        self._last_poll_error = ""
        self._last_poll_error_at = 0.0
        # Only the newly projected Native cards can produce
        # selections. Never consult the legacy persisted interaction store.
        query = getattr(update, "callback_query", None)
        if query is not None:
            message = getattr(query, "message", None)
            chat_id = _safe_int(getattr(getattr(message, "chat", None), "id", None))
            user_id = _safe_int(getattr(getattr(query, "from_user", None), "id", None))
            if chat_id is None or user_id is None or not self._matches_binding(chat_id=chat_id, user_id=user_id):
                return
            thread = _safe_int(getattr(message, "message_thread_id", None))
            message_id = _safe_int(getattr(message, "message_id", None))
            data = getattr(query, "data", None)
            if isinstance(data, str) and data.startswith(PREFIX):
                accepted = bool(getattr(query, "id", None)) and self.approval_cards.select(
                    chat_id, thread, user_id, message_id, data,
                )
                await query.answer("Decision received." if accepted else "Approval no longer available.")
                return
            selection = self.memory_cards.callback((chat_id, thread, user_id), message_id, getattr(query, "data", None))
            correlation = str(getattr(query, "id", "") or "")
            if selection is None or message_id is None or not correlation:
                await query.answer("This interaction is unavailable in the current native channel.")
                return
            handle = self.build_response_handle(reply_target=self._build_reply_target(
                chat_id=chat_id, user_id=user_id, message_id=message_id, thread_id=thread))
            accepted = self._offer_selection(handle, "callback:" + correlation, selection)
            if selection.card.kind == "skill_review":
                await query.answer("Selection received." if accepted else "Selection unconfirmed. Reopen /skill_review.")
            elif selection.card.kind.startswith("bunshin_"):
                await query.answer("Selection received." if accepted else "Selection unconfirmed. Check Bunshin task status.")
            elif selection.switch_back:
                await query.answer("Selection received." if accepted else "Selection unconfirmed. Reopen /model.")
            elif selection.card.kind == "model_switch_confirmation":
                # Ingress acceptance does not establish that the native owner
                # validated the draft, started Compact or committed a switch.
                notice = ("Switch requested. Wait for the result." if accepted
                          else "Selection unconfirmed. Reopen the model switch.")
                try:
                    async with asyncio.timeout(2):
                        await query.answer(notice)
                except Exception as error:
                    _LOG.warning("Telegram switch callback acknowledgement failed: %s", type(error).__name__)
                if accepted:
                    notice = ("Model switch requested. If Compact is needed, it runs on the current model first. "
                              "Wait for the final reply before sending more messages. Check /status for the active model.")
                try:
                    async with asyncio.timeout(4):
                        await self.application.bot.edit_message_text(
                            chat_id=chat_id, message_id=message_id, text=notice, reply_markup=None, parse_mode=None,
                        )
                except Exception as error:
                    _LOG.warning("Telegram switch receipt edit failed: %s", type(error).__name__)
            elif selection.card.kind == "control_panel":
                await query.answer("Selection received." if accepted else "Selection unconfirmed. Reopen /control.")
            elif selection.card.kind == "model_menu":
                await query.answer("Selection received." if accepted else "Selection unconfirmed. Reopen the model menu.")
            elif selection.card.kind == "reset_confirmation":
                await query.answer("Selection received." if accepted else "Selection unconfirmed. Reopen the reset confirmation.")
            elif selection.card.kind == "cache_warm_deadline":
                await query.answer("Selection received." if accepted else "Selection unconfirmed. Use /compact if needed.")
            else:
                await query.answer("Selection received for review." if accepted else "Selection unconfirmed. Reopen the Memory review.")
            return
        message = getattr(update, "effective_message", None)
        if message is None:
            return
        chat_id = _safe_int(getattr(getattr(message, "chat", None), "id", None))
        user_id = _safe_int(getattr(getattr(message, "from_user", None), "id", None))
        message_id = _safe_int(getattr(message, "message_id", None))
        if chat_id is None or user_id is None or message_id is None or not self._matches_binding(chat_id=chat_id, user_id=user_id):
            return
        thread = _safe_int(getattr(message, "message_thread_id", None))
        target = self._build_reply_target(chat_id=chat_id, message_id=message_id, thread_id=thread, user_id=user_id)
        handle = self.build_response_handle(reply_target=target)
        matched, selection = self.memory_cards.input((chat_id, thread, user_id), message)
        if matched:
            if selection is not None and self._offer_selection(handle, f"{chat_id}:{message_id}", selection):
                await self._send_receipt_marker_async(handle, {})
            else:
                if self.memory_cards.task_prompt(message):
                    await self._send_reply_async(handle, "Bunshin input is unavailable. Check task status.")
                else:
                    await self._send_reply_async(handle, "Memory review input is unavailable. Reopen the review.")
            return
        artifact = None
        try:
            body, artifact = await self._native_body(message)
            actor = f"{chat_id}:{thread or 'root'}:{user_id}"
            envelope = self.emit_normalized(
                EventEnvelope(event_kind=EventKind.USER_MESSAGE, source_kind=SourceKind.CHANNEL,
                              correlation_id=f"{chat_id}:{message_id}",
                              payload={"actor": actor, "body": body}),
                response_handle=handle,
            )
            if envelope is None:
                raise _rejected("native_ingress_refused")
        except Exception as error:
            # Provider-owned, fixed human diagnostic; no raw exception,
            # attachment data, endpoint secret or model turn is fabricated.
            if artifact is not None:
                await self._abort_file(artifact)
            reason = error.reason if isinstance(error, ChannelDeliveryError) else ""
            _LOG.warning("Native Telegram ingress refused: %s", reason if reason in _FILE_ERRORS else type(error).__name__)
            await self._send_reply_async(handle, _FILE_ERRORS.get(
                reason, "Pal could not confirm acceptance of this message or attachment on the native channel."))
            return
        if isinstance(artifact, FileReceipt):
            try:
                if not await artifact.settle(True):
                    _LOG.warning("Accepted Telegram attachment settlement pending")
            except Exception as error:
                _LOG.warning("Accepted Telegram attachment settlement failed: %s", type(error).__name__)
        await self._send_receipt_marker_async(handle, {})


    def _offer_selection(self, handle: ResponseHandle, request: str, selection: Selection) -> bool:
        chat, thread, user = scope_of(handle)
        # One selection attempt per physical card revision. A failed or
        # unconfirmed admission requires reopening rather than replaying.
        self.memory_cards.consume(selection)
        try:
            return self.emit_normalized(
                EventEnvelope(event_kind=EventKind.INTERACTION_RESULT, source_kind=SourceKind.CHANNEL,
                              correlation_id=request, payload={"actor": f"{chat}:{thread or 'root'}:{user}", "body": selection.body}),
                response_handle=handle,
            ) is not None
        except Exception as error:
            _LOG.warning("Native human card admission refused: %s", type(error).__name__)
            return False


class TelegramToolRenderer(BaseToolRenderer):
    """Only update the one progress card. Ordinary receipts stay silent."""

    def render_tool(self, echo: ToolEcho) -> ChannelMessage | None:
        if echo.tag != "checklist" or echo.tool_name not in (
            "", "upsert_checklist", "complete_checklist_step", "close_checklist",
        ):
            return None
        return super().render_tool(echo)


_TOOL_RENDERER = TelegramToolRenderer()


class TelegramPhysical(NativeEndpointAdapter):
    def __init__(self, binding: PhysicalBinding, offer: IngressOffer) -> None:
        if binding.provider != "telegram" or binding.kind != "telegram" or binding.version != _VERSION:
            raise ValueError("Telegram physical declaration differs")
        record = read_physical_endpoint(binding)
        endpoint = TelegramChannelEndpointFactory().create(
            record, runtime_root=binding.runtime_root, endpoint_type=NativeTelegramEndpoint,
        )
        if (not isinstance(endpoint, NativeTelegramEndpoint) or not endpoint._can_start()
                or endpoint.binding.binding_key != record.binding_key):
            raise ValueError("Telegram physical pairing unavailable")
        endpoint.peer_call = binding.peer_call
        # A Native cold mount is a continuation of this configured endpoint,
        # not a new bot installation. Preserve the existing SDK backlog.
        endpoint.drop_pending_updates_on_start = False
        self._telegram = endpoint
        self._detach_approval = None
        self._command_menu = binding.command_menu
        self._partial: dict[tuple[str, str, str, str], str] = {}
        super().__init__(binding, endpoint, offer, self._project, self._present)

    @staticmethod
    def _project(envelope: ChannelEnvelope) -> tuple[str, NativeBody]:
        return cast(str, envelope.event.payload["actor"]), cast(NativeBody, envelope.event.payload["body"])

    async def start(self) -> None:
        await super().start()
        if not self._telegram._authorized or not self._telegram._polling_running:
            raise _rejected("telegram_startup_failed")
        if self._command_menu:
            # Only the exact Native Control snapshot supplies this menu.
            # The legacy SDK presenter records provider-side failures;
            # menu cosmetics are not a second channel admission condition.
            await self._telegram._apply_control_catalog_async(
                {"commands": [{"command": name, "description": description}
                              for name, description in self._command_menu]}
            )

        self._detach_approval = attach_presenter(
            self.binding.runtime_root, self.binding.endpoint, self.binding.kind, self._telegram.approval_cards.present,
        )

    def _close_approvals(self) -> None:
        if self._detach_approval is not None:
            self._detach_approval()
            self._detach_approval = None
        self._telegram.approval_cards.close()

    async def quiesce(self) -> None:
        self._close_approvals()
        await super().quiesce()

    async def refresh_menu(self, menu: CommandMenu) -> None:
        self._command_menu = menu
        await self._telegram._apply_control_catalog_async(
            {"commands": [{"command": name, "description": text} for name, text in menu]}
        )

    def _default_task_route(self) -> tuple[str, dict[str, Any]] | None:
        binding = self._telegram.binding
        actor = _safe_int(binding.user_id)
        chat = _safe_int(binding.chat_id or binding.user_id)
        if not actor or not chat or not self._telegram._matches_binding(chat_id=chat, user_id=actor):
            return None
        scope = f"{self._telegram.endpoint.endpoint_id}:{chat}:root:{actor}"
        return scope, self._telegram._build_reply_target(chat_id=chat, user_id=actor)

    async def render_tool_echo(self, handle: ResponseHandle, frame: dict[str, Any]) -> None:
        if not self._bound or handle.endpoint_id != self.binding.endpoint:
            raise _rejected("native_echo_route")
        message = _TOOL_RENDERER.render(frame)
        if message is not None:
            await self._telegram._send_channel_message_async(handle, message)

    async def _present(self, handle: ResponseHandle, frames: tuple[NativeFrame, ...], kind: str) -> None:
        target = handle.reply_target
        chat = _safe_int(target.get("chat_id"))
        actor = _safe_int(target.get("user_id"))
        if kind in ("task_notice", "task_attachment", "task_card"):
            thread = _safe_int(target.get("thread_id"))
            message = _safe_int(target.get("message_id"))
            if (not chat or not actor or len(frames) != 1 or len(frames[0]) != (4 if kind == "task_notice" else 5 if kind == "task_card" else 8)
                    or frames[0][0] != kind or not frames[0][2] or not frames[0][3]
                    or (not message and self._default_task_route() != (frames[0][1], target))
                    or frames[0][1] != f"{handle.endpoint_id}:{chat}:{thread or 'root'}:{actor}"
                    or target != self._telegram._build_reply_target(chat_id=chat, message_id=message, thread_id=thread, user_id=actor)
                    or not self._telegram._matches_binding(chat_id=chat, user_id=actor)):
                raise TaskRouteRefused("telegram_task_route_invalid")
            if kind == "task_notice":
                await self._telegram._send_reply_async(handle, frames[0][3])
                return
            if kind == "task_card":
                mode, projection = frames[0][3:]
                if mode not in ("open", "resolve", "memory"):
                    raise TaskRouteRefused("telegram_task_mode_invalid")
                card = parse_projection("open" if mode == "memory" else mode, projection)
                if not (card.kind == "memory_candidate_approval" if mode == "memory" else card.kind.startswith(("bunshin_", "skill_review"))):
                    raise TaskRouteRefused("telegram_task_kind_invalid")
                if card.kind in ("skill_review_full", "skill_review_diff"):
                    name = "SKILL.md" if card.kind == "skill_review_full" else "skill.diff"
                    attachment = AttachmentSpec(path=name, file_name=name, mime_type="text/plain", caption="")
                    await self._telegram._send_attachment_async(handle, attachment, pinned=card.details.encode())
                    return
                await self._telegram.memory_cards.render(self._telegram, handle, card)
                return
            path, name, mime, caption, digest = frames[0][3:]

            def pin() -> bytes:
                content = Path(path).read_bytes()
                if hashlib.sha256(content).hexdigest() != digest:
                    raise TaskRouteRefused("task attachment changed")
                return content

            try:
                content = await asyncio.to_thread(pin)
            except OSError as exc:
                raise TaskRouteRefused("task attachment unavailable") from exc
            if not self._telegram._matches_binding(chat_id=chat, user_id=actor):
                raise TaskRouteRefused("telegram_task_route_changed")
            attachment = AttachmentSpec(path=path, file_name=name, mime_type=mime, caption=caption)
            await self._telegram._send_attachment_async(handle, attachment, pinned=content)
            return
        if chat is None or actor is None or not self._telegram._matches_binding(chat_id=chat, user_id=actor):
            raise _rejected("telegram_target_invalid")
        if kind == "maintenance":
            if frames != (("text", SLEEP_NOTICE_TEXT),):
                raise _rejected("native_notice_invalid")
            await self._telegram._send_reply_async(handle, SLEEP_NOTICE_TEXT)
            return
        if kind == "cache_hot_result":
            if (len(frames) != 1 or len(frames[0]) != 5 or frames[0][0] != "cache_hot_result" or frames[0][4] not in ("0", "1")):
                raise _rejected("native_cache_result_invalid")
            _, identity, outcome, proposal, warning = frames[0]
            if outcome not in ("compacted", "unavailable", "failed"):
                raise _rejected("native_cache_result_invalid")
            projection: CacheHotResult = ("result", identity, outcome, proposal or None, warning == "1")
            if not valid_cache_projection(projection):
                raise _rejected("native_cache_result_invalid")
            # Validate the entire optional review projection before sending
            # the fixed result. No arbitrary detached text is accepted.
            card = parse_projection("open", proposal) if proposal else None
            if card is not None and card.kind != "memory_candidate_approval":
                raise _rejected("native_cache_result_invalid")
            text = {
                "compacted": "Context compacted after cache keep-alive.",
                "unavailable": "Cache keep-alive ended; warm compact is no longer available. Use /compact if needed.",
                "failed": "Cache keep-alive ended; automatic warm compact did not complete. Use /compact if needed.",
            }[outcome]
            if warning == "1":
                text += "\n\nMemory proposal publication unconfirmed. Inspect /memory_review if needed."
            await self._telegram._send_reply_async(handle, text)
            if card is not None:
                await self._telegram.memory_cards.render(self._telegram, handle, card)
            return
        if kind == "cache_notice":
            if (len(frames) != 1 or len(frames[0]) != 8 or frames[0][0] != "cache_notice"
                    or any(not field.isascii() or not field.isdecimal() or len(field) > 20 for field in frames[0][5:7])):
                raise _rejected("native_cache_notice_invalid")
            _, identity, compact, dismiss, disable, tokens, seconds, reason = frames[0]
            projection: CacheNoticeShow = ("show", identity, compact, dismiss, disable, int(tokens), int(seconds), reason)
            if not valid_cache_projection(projection):
                raise _rejected("native_cache_notice_invalid")
            await self._telegram.memory_cards.cache_notice(self._telegram, handle, projection)
            return
        if kind == "cache_notice_withdraw":
            if (len(frames) != 1 or len(frames[0]) != 2 or frames[0][0] != "cache_notice_withdraw"
                    or not valid_cache_projection(("withdraw", frames[0][1]))):
                raise _rejected("native_cache_notice_invalid")
            await self._telegram.memory_cards.withdraw_cache_notice(self._telegram, handle, frames[0][1])
            return
        if kind not in ("terminal", "preview"):
            raise _rejected("native_presentation_kind")
        key = self._telegram._turn_stream_key(handle)
        text = self._partial.get(key, "")
        messages: list[str | Projection | ChannelStreamUpdate] = []
        # Validate the complete frame batch before physical submission.
        # Memory cards are opaque UI only, not action dispatch.
        for frame in frames:
            if len(frame) == 2 and frame[0] == "text":
                text += frame[1]
            elif kind == "terminal" and len(frame) == 3 and frame[0] == "failure":
                text += frame[2]
            elif frame == ("message_end",):
                if text.strip():
                    messages.append(ChannelStreamUpdate(
                        kind=ChannelStreamUpdateKind.DONE, text=text, finish_reason=LLMFinishReason.TOOL_CALLS.value,
                    ))
                text = ""
            elif kind == "terminal" and len(frame) == 3 and frame[0] == "interaction":
                if text:
                    messages.append(text)
                    text = ""
                messages.append(parse_projection(frame[1], frame[2]))
            elif kind == "terminal" and len(frame) == 3 and frame[0] == "complete":
                pass
            else:
                raise _rejected("native_presentation_frame")
        def body_size(item: str | Projection | ChannelStreamUpdate) -> int:
            body = item if isinstance(item, str) else item.text if isinstance(item, ChannelStreamUpdate) else item.details
            return len(body.encode("utf-8"))

        if sum(map(body_size, messages)) + body_size(text) > _MAX_BODY:
            raise _rejected("native_presentation_limit")
        if kind == "preview" and text:
            if key not in self._partial and len(self._partial) >= 64:
                raise _rejected("native_presentation_credit")
            # Telegram's existing delivery policy batches streamed text.
            # This is a nonterminal presentation buffer, not a send receipt.
            self._partial[key] = text
        else:
            self._partial.pop(key, None)
            if text:
                messages.append(text)
        if kind == "terminal" and len(messages) == 1 and isinstance(messages[0], str):
            if await self._telegram.memory_cards.resolve_panel(self._telegram, handle, messages[0]):
                return
        for message in messages:
            if isinstance(message, ChannelStreamUpdate):
                # Keep the reply route until turn termination. A Portal receipt
                # must include completion of the endpoint's ordered send.
                delivery = self._telegram.send_stream_update(handle, message)
                if delivery is None:
                    raise _rejected("telegram_tool_message_not_scheduled")
                await delivery
            elif isinstance(message, str):
                await self._telegram._send_reply_async(handle, message)
            else:
                await self._telegram.memory_cards.render(self._telegram, handle, message)

    async def stop(self) -> None:
        self._close_approvals()
        await self._telegram.approval_cards.drain()
        await super().stop()
        self._partial.clear()
        self._telegram.memory_cards.clear()
        if self._telegram._native_cleanup_failed:
            raise _rejected("telegram_cleanup_unconfirmed")


def _task_destination(provider: PhysicalProvider) -> tuple[str, str] | None:
    route = cast(TelegramPhysical, provider)._default_task_route()
    if route is None:
        return None
    scope, target = route
    return scope, json.dumps(target, separators=(",", ":"))


async def _refresh_menu(provider: PhysicalProvider, menu: CommandMenu) -> None:
    await cast(TelegramPhysical, provider).refresh_menu(menu)


def native_registration() -> PhysicalRegistration:
    return PhysicalRegistration("telegram", _VERSION, ("telegram",), TelegramPhysical, interactive=True, sleep_notice=True,
                                lifecycle_seconds=30.0, model_confirmation=True, cache_notice=True, cache_hot_result=True, reset_confirmation=True, model_menu=True, control_panel=True, task_notice=True, task_attachment=True, task_card=True, task_destination=_task_destination, menu_update=_refresh_menu,
                                auth_fields=("bot_token",))
