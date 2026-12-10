"""Private physical adapter fixture for the real Native review card protocol."""
from __future__ import annotations

import json
import os

from pal.channel.native_endpoint_adapter import NativeEndpointAdapter
from pal.channel.native_physical_provider import (
    IngressOffer, PhysicalBinding, PhysicalProviderRegistry, PhysicalRegistration,
)
from pal.shared.agent_io import EndpointConfig, ResponseHandle
from pal.shared.enums import EventKind
from tests.isolated_demo.developer.python_channel_fixture import Endpoint, _trace


class Provider(NativeEndpointAdapter):
    def __init__(self, binding: PhysicalBinding, offer: IngressOffer) -> None:
        self.mode = os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE", "normal")
        endpoint = Endpoint(EndpointConfig(binding.endpoint, binding.kind, "private-provider-binding"))
        super().__init__(binding, endpoint, offer, self._project_input, self._present)
        self.serial = 0

    @staticmethod
    def _project_input(envelope):
        # Only authenticated fixture events supply this actor; body is the
        # normalized selection, never authoritative action arguments.
        return envelope.event.payload["actor"], envelope.event.payload["body"]

    def _emit(self, request, body, *, actor="fixture-user", user="fixture-user", selection=False):
        assert self.endpoint.accept_raw(
            {"actor": actor, "body": body},
            event_kind=EventKind.INTERACTION_RESULT if selection else EventKind.USER_MESSAGE,
            correlation_id=request,
            reply_target={"chat_id": "fixture-chat", "user_id": user, "request": request},
        ) is not None

    async def start(self):
        _trace(self.binding, "start")
        await super().start()
        self._emit("review-open", "/memory_review")

    @staticmethod
    def _token(card, label):
        rows = [*card["buttons"], *(row for item in card["items"] for row in item["buttons"])]
        return next(item["token"] for row in rows for item in row if item["label"] == label)

    async def _present(self, handle: ResponseHandle, frames: tuple[tuple[str, ...], ...], kind: str):
        _trace(self.binding, "render")
        request = handle.reply_target["request"]
        if kind == "preview":
            return
        print(json.dumps({"event": "external_review_reply", "request": request, "frames": frames}, ensure_ascii=False), flush=True)
        if request == "review-open":
            if self.mode == "noninteractive":
                self._emit("ordinary", "ordinary external question")
                self._emit("quit", "/quit")
                return
            interaction = next(frame for frame in frames if frame[0] == "interaction")
            assert interaction[1] == "open"
            card = json.loads(interaction[2])
            token = self._token(card, "Accept" if self.mode == "commit" else "Reject")
            body = ("interaction", card["interaction_id"], token, None)
            self._emit("wrong-actor", body, actor="another-user", user="another-user", selection=True)
            # Even a mistakenly reused physical actor scope cannot bypass
            # the independently checked durable conversation identity.
            self._emit("wrong-owner", body, user="another-user", selection=True)
            self._emit("accept" if self.mode == "commit" else "reject", body, selection=True)
        elif request in ("reject", "accept"):
            interaction = next(frame for frame in frames if frame[0] == "interaction")
            assert interaction[1] == "update"
            card = json.loads(interaction[2])
            self._emit("finish", ("interaction", card["interaction_id"], self._token(card, "Submit accepted items" if self.mode == "commit" else "Finish without saving"), None), selection=True)
        elif request == "finish":
            interaction = next(frame for frame in frames if frame[0] == "interaction")
            assert interaction[1] == "resolve"
            self._emit("ordinary", "ordinary external question")
            self._emit("quit", "/quit")
        assert not self.endpoint.mailbox.has_pending()

    async def quiesce(self):
        _trace(self.binding, "quiesce")
        await super().quiesce()

    async def stop(self):
        _trace(self.binding, "stop")
        await super().stop()


_registry = PhysicalProviderRegistry((
    PhysicalRegistration("fixture-provider", "1.0.0", ("fixture_provider",), Provider,
                         interactive=os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE") != "noninteractive"),
))


def open_queue(root, endpoint, kind, provider, version, ticket, command_menu=()):
    return _registry.open_queue(root, endpoint, kind, provider, version, ticket, command_menu)


def take_input(ticket):
    return _registry.take_input(ticket)


def route_snapshot(ticket, key):
    return _registry.route_snapshot(ticket, key)


def submit(ticket, presentation):
    return _registry.submit(ticket, presentation)


def take_receipt(ticket):
    return _registry.take_receipt(ticket)


def close_queue(ticket):
    return _registry.close_queue(ticket)
