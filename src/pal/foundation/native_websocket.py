"""Provider-blind WebSocket compatibility port on the Resident FF loop."""
from __future__ import annotations

from dataclasses import dataclass
import json
from typing import Any, Protocol


class WebSocketSessionPort(Protocol):
    def ws_stage(self, config: str) -> str: ...
    def ws_perform(self, identity: str, operation: str) -> str: ...
    def ws_cancel(self, identity: str) -> bool: ...
    def ws_close(self, identity: str) -> bool: ...


@dataclass(frozen=True)
class WebSocketConnect:
    url: str
    headers: tuple[tuple[str, bytes], ...] = ()
    timeout_ms: int = 10000
    max_message_bytes: int = 64 * 1024 * 1024


class WebSocketError(RuntimeError):
    pass


class WebSocketUpgradeRejected(WebSocketError):
    def __init__(self, status: int, headers: tuple[tuple[str, bytes], ...], body: bytes, *, body_complete: bool):
        self.status, self.headers, self.body, self.body_complete = status, headers, body, body_complete
        super().__init__(f"WebSocket upgrade rejected: HTTP {status}")


class WebSocketTransportFailure(WebSocketError):
    def __init__(self, kind: int, extent: int, code: int):
        self.kind, self.extent, self.code = kind, extent, code
        super().__init__(f"native WebSocket operation failed ({kind}, {extent}, {code})")


class WebSocketClosed(WebSocketError):
    def __init__(self, code: int | None, reason: str):
        self.code, self.reason = code, reason
        super().__init__(f"WebSocket closed ({code})")


class WebSocketConnection(Protocol):
    def open(self) -> None: ...
    def send(self, message: str | bytes, *, timeout: float) -> None: ...
    def recv(self, *, timeout: float) -> str | bytes: ...
    def is_open(self) -> bool: ...
    def cancel(self) -> None: ...
    def close(self) -> None: ...


class WebSocketPort(Protocol):
    def stage(self, connect: WebSocketConnect) -> WebSocketConnection: ...


class NativeWebSocketConnection:
    def __init__(self, session: WebSocketSessionPort, identity: str):
        self._session, self._identity = session, identity

    def _perform(self, operation: dict[str, Any], expected: str) -> dict[str, Any]:
        value = json.loads(self._session.ws_perform(self._identity, json.dumps(operation, separators=(",", ":"))))
        if not isinstance(value, dict):
            raise WebSocketError("invalid native WebSocket result")
        match value["kind"]:
            case "rejected":
                raise WebSocketUpgradeRejected(value["status"], tuple((n, bytes.fromhex(v)) for n, v in value["headers"]),
                                               bytes.fromhex(value["body"]), body_complete=value["body_complete"])
            case "failure":
                raise WebSocketTransportFailure(value["code"], value["extent"], value["transport_code"])
            case "closed":
                raise WebSocketClosed(value["code"], value["reason"])
            case "cancelled":
                raise WebSocketError("native WebSocket cancelled")
            case _:
                if value["kind"] != expected:
                    raise WebSocketError("unexpected native WebSocket result")
                return value

    def open(self) -> None:
        self._perform({"kind": "open"}, "opened")

    def send(self, message: str | bytes, *, timeout: float) -> None:
        text = isinstance(message, str)
        data = message.encode() if isinstance(message, str) else message
        self._perform({"kind": "send", "text": text, "bytes": data.hex(),
                       "timeout_ms": max(1, round(timeout * 1000))}, "sent")

    def recv(self, *, timeout: float) -> str | bytes:
        value = self._perform({"kind": "receive", "timeout_ms": max(1, round(timeout * 1000))}, "message")
        data = bytes.fromhex(value["bytes"])
        return data.decode("utf-8") if value["text"] else data

    def is_open(self) -> bool:
        try:
            return bool(self._perform({"kind": "probe"}, "available")["open"])
        except WebSocketError:
            return False

    def cancel(self) -> None:
        self._session.ws_cancel(self._identity)

    def close(self) -> None:
        if not self._session.ws_close(self._identity):
            raise WebSocketError("native WebSocket close unconfirmed")


class NativeWebSocketTransport:
    def __init__(self, session: WebSocketSessionPort, *, direct: bool = False, ca_bundle: str | None = None):
        self._session, self._direct, self._ca_bundle = session, direct, ca_bundle

    def stage(self, connect: WebSocketConnect) -> NativeWebSocketConnection:
        identity = self._session.ws_stage(json.dumps({
            "url": connect.url, "headers": [(name, value.hex()) for name, value in connect.headers],
            "timeout_ms": connect.timeout_ms, "max_message_bytes": connect.max_message_bytes,
            "direct": self._direct, "ca": self._ca_bundle,
        }, separators=(",", ":")))
        try:
            return NativeWebSocketConnection(self._session, identity)
        except BaseException:
            self._session.ws_close(identity)
            raise
