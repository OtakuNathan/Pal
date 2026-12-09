"""Local physical-language fixture; production facade owns the event loop."""
from __future__ import annotations

import asyncio
import json
import os
import threading
from typing import Any

from pal.channel.channel_endpoint_queue_base import ChannelEndpointQueueBase
from pal.channel.native_endpoint_adapter import NativeEndpointAdapter
from pal.channel.native_physical_provider import (
    IngressOffer, PhysicalBinding, PhysicalProviderRegistry, PhysicalRegistration,
)
from pal.shared.agent_io import EndpointConfig, ResponseHandle
from pal.shared.enums import EventKind


class Endpoint(ChannelEndpointQueueBase):
    def normalize_raw(self, payload: Any) -> dict[str, Any]:
        return dict(payload)

    def send_reply(self, response_handle: ResponseHandle, text: str) -> None:
        print(json.dumps({"event": "python_reply", "request": response_handle.reply_target["request"], "text": text}), flush=True)

    def inspect_health(self) -> dict[str, Any]:
        return {"healthy": True}

    def inspect_auth_state(self) -> dict[str, Any]:
        return {"local": True}


def _trace(binding: PhysicalBinding, phase: str) -> None:
    with (binding.runtime_root / "physical-lifecycle.jsonl").open("a") as file:
        file.write(json.dumps({"ticket": binding.ticket, "phase": phase, "thread": threading.get_ident()}) + "\n")


class Provider(NativeEndpointAdapter):
    def __init__(self, binding: PhysicalBinding, offer: IngressOffer) -> None:
        self.mode = os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE", "normal")
        self.partial: dict[str, str] = {}
        endpoint = Endpoint(EndpointConfig(binding.endpoint, binding.kind, "private-provider-binding"))
        super().__init__(binding, endpoint, offer,
                         lambda envelope: (envelope.event.payload.get("actor", "fixture-actor"), envelope.event.payload["body"]),
                         self._present)

    async def start(self) -> None:
        _trace(self.binding, "start")
        await super().start()
        if self.mode == "start-failure":
            raise OSError("fixture partial startup failed")
        first = (("text", "/status as ordinary user text"), ("text", " external fixture question"))
        if self.mode in {"rich-image", "invalid-image", "image-no-vision"}:
            data = "data:image/png;base64,YQ==" if self.mode != "invalid-image" else "file:///private-fixture-path"
            first = (("text", "Compare image: "), ("image", data, "image/png"), ("text", " with this text."))
        if self.mode == "after-image":
            first = (("text", "Follow up after image."),)
        bodies = (first,) if self.mode.startswith("memory-notice") else (first, "/status", "/quit")
        if self.mode == "model-choice-native":
            bodies = ("/model mirror-offline low",)
        if self.mode == "cache-notice-native":
            bodies = ("first cache question", "second cache question")
        for i, body in enumerate(bodies):
            self.endpoint.accept_raw(
                {"body": body, "opaque_provider_metadata": "private-fixture-peer"},
                event_kind=EventKind.USER_MESSAGE,
                correlation_id=f"python-private-{i}",
                reply_target={"opaque_peer": "private-fixture-peer", "request": f"python-private-{i}"},
            )
        assert not self.endpoint.mailbox.has_pending()

    async def _present(self, handle: ResponseHandle, frames: tuple[tuple[str, ...], ...], kind: str) -> None:
        _trace(self.binding, "render")
        request = handle.reply_target["request"]
        if self.mode == "cache-notice-native" and kind in ("cache_notice", "cache_notice_withdraw", "cache_hot_result"):
            assert request == "python-private-0"
            print(json.dumps({"event": kind, "request": request, "frames": frames}), flush=True)
            return
        if kind == "maintenance":
            from pal.channel.native_physical_queue import SLEEP_NOTICE_TEXT
            assert frames == (("text", SLEEP_NOTICE_TEXT),) and request == "python-private-0"
            (self.binding.runtime_root / "fixture-entered-notice").touch()
            async with asyncio.timeout(4):
                while not (self.binding.runtime_root / "fixture-release-notice").exists():
                    await asyncio.sleep(.01)
            if self.mode == "memory-notice-failure":
                raise OSError("fixture notice delivery refused")
            self.endpoint.send_reply(handle, SLEEP_NOTICE_TEXT)
            return
        text = self.partial.get(request, "")
        model_card = None
        for frame in frames:
            if frame[0] == "text":
                text += frame[1]
            elif frame[0] == "failure":
                text += frame[2]
            elif self.mode == "model-choice-native" and frame[0] == "interaction":
                model_card = json.loads(frame[2])
                assert model_card["interaction_kind"] == "model_switch_confirmation"
                text += model_card["text"]
        # Physical receipt intentionally arrives after business settlement.
        await asyncio.sleep(0.03)
        if kind == "preview":
            self.partial[request] = text
        else:
            self.partial.pop(request, None)
            if self.mode == "render-failure" and request == "python-private-0":
                raise OSError("fixture presentation refused")
            self.endpoint.send_reply(handle, text)
            if self.mode == "model-choice-native" and model_card:
                card_id = model_card["interaction_id"]
                token = model_card["buttons"][0][0]["token"]
                # These are exact synthetic physical ingress facts, never
                # model output or actions derived from a provider response.
                attempts = (
                    ("foreign-actor", ("model_confirmation", card_id, token, None), EventKind.INTERACTION_RESULT),
                    ("fixture-actor", ("model_confirmation", card_id, token + "x", None), EventKind.INTERACTION_RESULT),
                    ("fixture-actor", ("model_confirmation", card_id, token, None), EventKind.INTERACTION_RESULT),
                    ("fixture-actor", ("model_confirmation", card_id, token, None), EventKind.INTERACTION_RESULT),
                    ("fixture-actor", "ordinary after native choice", EventKind.USER_MESSAGE),
                    ("fixture-actor", "/quit", EventKind.USER_MESSAGE),
                )
                for index, (actor, body, event_kind) in enumerate(attempts, 1):
                    correlation = f"python-private-{index}"
                    self.endpoint.accept_raw({"body": body, "actor": actor}, event_kind=event_kind,
                                             correlation_id=correlation,
                                             reply_target={"opaque_peer": actor, "request": correlation})
            if self.mode.startswith("memory-notice"):
                (self.binding.runtime_root / "fixture-ordinary-replied").touch()

    async def quiesce(self) -> None:
        _trace(self.binding, "quiesce")
        await super().quiesce()
        if self.mode == "quiesce-failure":
            raise OSError("fixture quiesce failed")

    async def stop(self) -> None:
        _trace(self.binding, "stop")
        await super().stop()
        if self.mode == "stop-failure":
            raise OSError("fixture stop failed")


_model_choice_fixture = os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE") == "model-choice-native"
_cache_notice_fixture = os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE") == "cache-notice-native"
_registry = PhysicalProviderRegistry((PhysicalRegistration("fixture-provider", "1.0.0", ("fixture_provider",), Provider,
    interactive=_model_choice_fixture or _cache_notice_fixture, model_confirmation=_model_choice_fixture, cache_notice=_cache_notice_fixture, cache_hot_result=_cache_notice_fixture,
    sleep_notice=os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE", "").startswith("memory-notice")),))


def open_queue(root: str, endpoint: str, kind: str, provider: str, version: str, ticket: str) -> int:
    from pathlib import Path
    _trace(PhysicalBinding(Path(root), endpoint, kind, provider, version, ticket), "portal-open")
    return _registry.open_queue(root, endpoint, kind, provider, version, ticket)


def take_input(ticket: str):
    value = _registry.take_input(ticket)
    mode = os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE")
    if value is not None and mode == "bad-input":
        return ("bad",)
    if value is not None and mode == "stale-token" and value[1] == "python-private-1":
        return (value[0], value[1], value[2] - 1, value[3])
    return value


def route_snapshot(ticket, key):
    if os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE") == "snapshot-refused" and key[0] == "python-private-0":
        return None
    return _registry.route_snapshot(ticket, key)


def submit(ticket: str, presentation):
    return _registry.submit(ticket, presentation)


def submit_sleep_notice(ticket: str, notice):
    return _registry.submit_sleep_notice(ticket, notice)


def submit_cache_notice(ticket: str, notice):
    return _registry.submit_cache_notice(ticket, notice)


def take_receipt(ticket: str):
    mode = os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE")
    receipt = _registry.take_receipt(ticket)
    if receipt and mode == "lost-receipt":
        return None
    if receipt and mode == "bad-receipt":
        return (receipt[0] + 1, receipt[1], receipt[2])
    return receipt


def close_queue(ticket: str) -> int:
    return _registry.close_queue(ticket)
