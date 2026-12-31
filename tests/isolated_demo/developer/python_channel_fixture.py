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
        self.reset_cards: list[dict[str, Any]] = []
        self.model_menus: list[dict[str, Any]] = []
        self.panel_cards: list[dict[str, Any]] = []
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
        bodies = (first,) if self.mode.startswith("memory-notice") or self.mode in {"bad-receipt", "lost-receipt"} else (first, "/status", "/quit")
        if self.mode == "model-choice-native":
            bodies = ("/model mirror-offline low",)
        if self.mode == "reset-choice-native":
            bodies = ("before reset card",)
        if self.mode == "model-menu-native":
            bodies = ("/model",)
        if self.mode == "control-panel-native":
            bodies = ("/control",)
        if self.mode == "cache-notice-native":
            bodies = ("first cache question", "second cache question")
        if self.mode == "interjection":
            # This scenario asks a specific, independently mounted tool for its inventory.
            while not (self.binding.runtime_root / "proactive-ready").exists():
                await asyncio.sleep(.01)
            bodies = ("first actor question", "same actor addition one", "same actor addition two", "other actor question", "/quit")
        for i, body in enumerate(bodies):
            payload = {"body": body, "opaque_provider_metadata": "private-fixture-peer"}
            if self.mode == "interjection" and i == 3:
                payload["actor"] = "other-actor"
            self.endpoint.accept_raw(
                payload,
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
        reset_card = None
        menu_card = None
        for frame in frames:
            if frame[0] == "text":
                text += frame[1]
            elif frame[0] == "failure":
                text += frame[2]
            elif self.mode == "model-choice-native" and frame[0] == "interaction":
                model_card = json.loads(frame[2])
                assert model_card["interaction_kind"] == "model_switch_confirmation"
                text += model_card["text"]
            elif self.mode == "control-panel-native" and frame[0] == "interaction":
                menu_card = json.loads(frame[2])
                assert menu_card["interaction_kind"] in ("control_panel", "reset_confirmation")
                text += menu_card["text"]
            elif self.mode == "model-menu-native" and frame[0] == "interaction":
                menu_card = json.loads(frame[2])
                assert menu_card["interaction_kind"] in ("model_menu", "model_switch_confirmation")
                text += menu_card["text"]
            elif self.mode == "reset-choice-native" and frame[0] == "interaction":
                reset_card = json.loads(frame[2])
                assert reset_card["interaction_kind"] == "reset_confirmation"
                text += reset_card["text"]
        # Physical receipt intentionally arrives after business settlement.
        await asyncio.sleep(0.03)
        if kind == "preview":
            self.partial[request] = text
        else:
            self.partial.pop(request, None)
            if self.mode == "render-timeout" and request == "python-private-0":
                await asyncio.sleep(30)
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
            if self.mode == "control-panel-native":
                def emit(index, body, actor="fixture-actor", event_kind=EventKind.USER_MESSAGE):
                    correlation = f"python-private-{index}"
                    self.endpoint.accept_raw({"body": body, "actor": actor}, event_kind=event_kind,
                                             correlation_id=correlation,
                                             reply_target={"opaque_peer": actor, "request": correlation})

                def select(index, card, label, actor="fixture-actor", suffix="", tag="control_panel"):
                    token = next(button["token"] for row in card["buttons"] for button in row if button["label"] == label)
                    emit(index, (tag, card["interaction_id"], token + suffix, None), actor, EventKind.INTERACTION_RESULT)

                if request == "python-private-0":
                    self.panel_cards.append(menu_card)
                    emit(1, "/control")
                elif request == "python-private-1":
                    old = self.panel_cards[0]
                    assert old["interaction_id"] != menu_card["interaction_id"]
                    select(2, menu_card, "Pal Status", "foreign-actor")
                    select(3, old, "Pal Status")
                    select(4, menu_card, "Pal Status", suffix="x")
                    select(5, menu_card, "Pal Status", tag="model_menu")
                    select(6, menu_card, "Pal Status")
                    select(7, menu_card, "Pal Status")
                    emit(8, "/control")
                elif request == "python-private-8":
                    select(9, menu_card, "Log")
                elif request == "python-private-9":
                    emit(10, "/control")
                elif request == "python-private-10":
                    select(11, menu_card, "Reset Memory")
                elif request == "python-private-11":
                    assert menu_card["interaction_kind"] == "reset_confirmation"
                    emit(12, "/status")
                    emit(13, "/quit")
            if self.mode == "model-menu-native" and menu_card:
                def emit(index, body, actor="fixture-actor", event_kind=EventKind.USER_MESSAGE):
                    correlation = f"python-private-{index}"
                    self.endpoint.accept_raw({"body": body, "actor": actor}, event_kind=event_kind,
                                             correlation_id=correlation,
                                             reply_target={"opaque_peer": actor, "request": correlation})

                def select(index, card, label, actor="fixture-actor", suffix=""):
                    token = next(button["token"] for row in card["buttons"] for button in row if button["label"] == label)
                    tag = "model_menu" if card["interaction_kind"] == "model_menu" else "model_confirmation"
                    emit(index, (tag, card["interaction_id"], token + suffix, None), actor, EventKind.INTERACTION_RESULT)

                if request == "python-private-0":
                    self.model_menus.append(menu_card)
                    emit(1, "/model")
                elif request == "python-private-1":
                    old = self.model_menus[0]
                    assert old["interaction_id"] != menu_card["interaction_id"]
                    select(2, menu_card, "offline (mirror-offline)", "foreign-actor")
                    select(3, old, "offline (mirror-offline)")
                    select(4, menu_card, "offline (mirror-offline)", suffix="x")
                    select(5, menu_card, "offline (mirror-offline)")
                    select(6, menu_card, "offline (mirror-offline)")
                elif request == "python-private-5":
                    select(7, menu_card, "low")
                    select(8, menu_card, "high")
                elif request == "python-private-7":
                    select(9, menu_card, "Confirm switch")
                    select(10, menu_card, "Confirm switch")
                    emit(11, "/think")
                elif request == "python-private-11":
                    select(12, menu_card, "high")
                    select(13, menu_card, "[active] low")
                    emit(14, "ordinary after model menu choices")
                    emit(15, "/quit")
                else:
                    raise AssertionError(request)
            if self.mode == "reset-choice-native":
                def emit(index, body, actor="fixture-actor", event_kind=EventKind.USER_MESSAGE):
                    correlation = f"python-private-{index}"
                    self.endpoint.accept_raw({"body": body, "actor": actor}, event_kind=event_kind,
                                             correlation_id=correlation,
                                             reply_target={"opaque_peer": actor, "request": correlation})

                def select(index, card, button, actor="fixture-actor", suffix=""):
                    token = card["buttons"][button][0]["token"] + suffix
                    emit(index, ("reset_confirmation", card["interaction_id"], token, None), actor, EventKind.INTERACTION_RESULT)

                if request == "python-private-0":
                    emit(1, "/reset")
                elif reset_card is not None:
                    self.reset_cards.append(reset_card)
                    if len(self.reset_cards) == 1:
                        emit(2, "/reset")
                    elif len(self.reset_cards) == 2:
                        prior = self.reset_cards[0]
                        assert prior["interaction_id"] == reset_card["interaction_id"]
                        assert prior["revision"] != reset_card["revision"]
                        # Inject exact synthetic human facts through the physical
                        # queue; the core, not the Telegram presentation, must reject.
                        select(3, reset_card, 0, "foreign-actor")
                        select(4, prior, 0)
                        select(5, reset_card, 0, suffix="x")
                        select(6, reset_card, 1)
                        select(7, reset_card, 0)
                        emit(8, "after reset cancellation")
                        emit(9, "/reset")
                    else:
                        assert len(self.reset_cards) == 3
                        select(10, reset_card, 0)
                        select(11, reset_card, 1)
                        emit(12, "after reset confirmation")
                        emit(13, "/quit")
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
_reset_choice_fixture = os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE") == "reset-choice-native"
_model_menu_fixture = os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE") == "model-menu-native"
_panel_fixture = os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE") == "control-panel-native"
_registry = PhysicalProviderRegistry((PhysicalRegistration("fixture-provider", "1.0.0", ("fixture_provider",), Provider,
    interactive=_model_choice_fixture or _cache_notice_fixture or _reset_choice_fixture or _model_menu_fixture or _panel_fixture, reset_confirmation=_reset_choice_fixture or _panel_fixture, model_menu=_model_menu_fixture or _panel_fixture, control_panel=_panel_fixture, model_confirmation=_model_choice_fixture or _model_menu_fixture, cache_notice=_cache_notice_fixture, cache_hot_result=_cache_notice_fixture,
    sleep_notice=os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE", "").startswith("memory-notice")),))


def open_queue(root: str, endpoint: str, kind: str, provider: str, version: str, ticket: str, command_menu=()) -> int:
    from pathlib import Path
    _trace(PhysicalBinding(Path(root), endpoint, kind, provider, version, ticket), "portal-open")
    return _registry.open_queue(root, endpoint, kind, provider, version, ticket, command_menu)


def take_input(ticket: str):
    value = _registry.take_input(ticket)
    mode = os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE")
    if value is not None and mode == "input-exception":
        raise RuntimeError("private-fixture-internal-error")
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

# Missing required ports must prevent even a partial provider opening.
if os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE") == "missing-close":
    del close_queue
elif os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE") == "noncallable-close":
    close_queue = None
