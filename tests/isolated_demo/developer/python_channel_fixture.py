"""Local physical-language fixture. Only channel normalization and render."""
from __future__ import annotations

import json
import os
import threading
import time
from typing import Any

from pal.channel.channel_endpoint_queue_base import ChannelEndpointQueueBase
from pal.channel.native_physical_queue import NativePhysicalQueue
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


class Provider:
    def __init__(self, endpoint: str, kind: str) -> None:
        self.endpoint = Endpoint(EndpointConfig(endpoint, kind, "private-provider-binding"))
        self.endpoint.defer_control_classification = True
        self.ready = threading.Event()
        self.stop = threading.Event()
        self.queue = NativePhysicalQueue(endpoint, self.ready.set)
        self.mode = os.environ.get("PAL_NATIVE_CHANNEL_FIXTURE_MODE", "normal")
        self.partial: dict[str, str] = {}
        self.endpoint.offer_ingress = lambda _, envelope: self.queue.offer(
            envelope, "fixture-actor", envelope.event.payload["body"]
        )
        for i, body in enumerate(((("text", "/status as ordinary user text"), ("text", " external fixture question")), "/status", "/quit")):
            self.endpoint.accept_raw(
                {"body": body, "opaque_provider_metadata": "private-fixture-peer"},
                event_kind=EventKind.USER_MESSAGE,
                correlation_id=f"python-private-{i}",
                reply_target={"opaque_peer": "private-fixture-peer", "request": f"python-private-{i}"},
            )
        assert not self.endpoint.mailbox.has_pending()
        self.worker = threading.Thread(target=self.run, name="physical-provider", daemon=True)
        self.worker.start()

    def render(self, handle: ResponseHandle, frames: tuple[tuple[str, ...], ...], kind: str) -> None:
        request = handle.reply_target["request"]
        text = self.partial.get(request, "")
        for frame in frames:
            if frame[0] == "text":
                text += frame[1]
            elif frame[0] == "failure":
                text += frame[2]
        # The physical receipt intentionally arrives after the native
        # business route settles. Buffered ordinary input must wait.
        time.sleep(0.03)
        if kind == "preview":
            self.partial[request] = text
        else:
            self.partial.pop(request, None)
            if self.mode == "render-failure" and request == "python-private-0":
                raise OSError("fixture presentation refused")
            self.endpoint.send_reply(handle, text)

    def run(self) -> None:
        while not self.stop.is_set():
            self.ready.wait()
            self.ready.clear()
            while not self.stop.is_set() and self.queue.render_one(self.render):
                pass

    def close(self) -> bool:
        self.stop.set()
        self.ready.set()
        self.worker.join(timeout=5)
        if self.worker.is_alive():
            return False
        return self.queue.close()


_providers: dict[str, Provider] = {}


def open_queue(root: str, endpoint: str, kind: str, provider: str, version: str) -> int:
    if not root or kind != "fixture_provider" or provider != "fixture-provider" or version != "1.0.0" or endpoint in _providers:
        return -1
    instance = Provider(endpoint, kind)
    _providers[endpoint] = instance
    return instance.queue.wake_fd


def take_input(endpoint: str):
    provider = _providers[endpoint]
    value = provider.queue.take_input()
    if value is not None and provider.mode == "bad-input":
        return ("bad",)
    return value


def submit(endpoint: str, presentation):
    return _providers[endpoint].queue.submit(presentation)


def take_receipt(endpoint: str):
    provider = _providers[endpoint]
    receipt = provider.queue.take_receipt()
    if receipt and provider.mode == "lost-receipt":
        return None
    if receipt and provider.mode == "bad-receipt":
        return (receipt[0] + 1, receipt[1], receipt[2])
    return receipt


def close_queue(endpoint: str) -> int:
    provider = _providers.pop(endpoint, None)
    return 0 if provider is None or provider.close() else 1
