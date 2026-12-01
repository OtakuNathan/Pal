"""Persistent Responses WebSocket surface beneath the shared JSON pipeline.

Each request carries a full replay and may reference a matching prefix on the leased connection.
Only a fully received successful terminal response makes a socket reusable.
"""
from __future__ import annotations

import hashlib
import json
import time
from collections.abc import Callable, Iterator
from dataclasses import dataclass, field
from threading import RLock
from typing import Any
from urllib.parse import urlsplit, urlunsplit


from pal.foundation.native_websocket import (
    WebSocketConnection, WebSocketPort, WebSocketConnect, WebSocketUpgradeRejected,
)
from pal.foundation.fd_lease import FdCapability, FdCloseOutcome, FdLease, FdLeaseCancelledError
from pal.llm.ir import WireShape
from pal.llm.shapes.base import _JSONFrame
from pal.llm.transport_contracts import (
    AuthenticatedTransportRequest as SDKTransportRequest, LLMHTTPTransportError,
    LLMProviderStartedError, LLMTransportError,
)
from pal.shared.json_values import thaw_json


_CONNECTION_MAX_AGE = 55 * 60  # Reconnect before the provider's 60-minute limit.
_POLL_SECONDS = 0.1
_TERMINAL_EVENTS = frozenset({"response.completed", "response.failed", "response.incomplete", "error"})


def _websocket_url(base_url: str) -> str:
    parsed = urlsplit(base_url)
    scheme = {"https": "wss", "http": "ws", "wss": "wss", "ws": "ws"}.get(parsed.scheme)
    if scheme is None or not parsed.netloc or parsed.username or parsed.password or parsed.query or parsed.fragment:
        raise ValueError("WebSocket transport requires a base URL without credentials, query or fragment")
    path = parsed.path.rstrip("/")
    if not path.endswith("/responses"):
        path += "/responses"
    return urlunsplit((scheme, parsed.netloc, path, "", ""))


def connect(*args: Any, **kwargs: Any) -> Any:
    # Preserve the existing connector injection point without importing the
    # Python WebSocket implementation on the native path.
    from websockets.sync.client import connect as legacy_connect
    return legacy_connect(*args, **kwargs)


def _connect(request: SDKTransportRequest) -> Any:
    from websockets.exceptions import InvalidStatus
    try:
        return connect(
            _websocket_url(request.base_url),
            additional_headers={"Authorization": "Bearer " + request.api_key} if request.api_key else {},
            open_timeout=min(10.0, request.timeout_seconds),
            close_timeout=1.0,
            max_size=None,
        )
    except InvalidStatus as exc:
        response = exc.response
        try:
            payload = json.loads(response.body)
        except (ValueError, TypeError, UnicodeError):
            payload = {"error": {"code": "request_failed", "message": "WebSocket upgrade rejected"}}
        if not isinstance(payload, dict):
            payload = {"error": {"code": "request_failed"}}
        raise LLMHTTPTransportError(
            payload, status=response.status_code,
            request_id=response.headers.get("x-request-id") or response.headers.get("openai-request-id", ""),
        ) from exc


class _LegacySocket:
    """Compatibility wrapper for the existing injectable Python connector."""
    def __init__(self, connection: Any):
        self.connection = connection

    def open(self) -> None:
        pass  # The legacy connector performs the handshake itself.

    def is_open(self) -> bool:
        from websockets.protocol import State
        return self.connection.state == State.OPEN

    def send(self, message: str | bytes, *, timeout: float) -> None:
        self.connection.send(message)

    def recv(self, *, timeout: float) -> str | bytes:
        return self.connection.recv(timeout=min(_POLL_SECONDS, timeout))

    def cancel(self) -> None:
        pass  # Its existing short read wait observes cancellation.

    def close(self) -> None:
        self.connection.close()


@dataclass
class _SocketGraph:
    # Compatibility retains the exact original resource for FdLease's
    # quarantine evidence. All operations use the typed adapter.
    connection: Any = None
    io: WebSocketConnection | None = None
    last_response_id: str = ""
    cancelled: bool = False
    lock: RLock = field(default_factory=RLock, repr=False)

    def interrupt(self) -> None:
        with self.lock:
            self.cancelled = True
            if self.io is not None:
                self.io.cancel()

    def is_open(self) -> bool:
        return self.io is None or self.io.is_open()

    def send(self, message: str, timeout: float) -> None:
        assert self.io is not None
        self.io.send(message, timeout=timeout)

    def receive(self, timeout: float) -> str | bytes:
        assert self.io is not None
        return self.io.recv(timeout=timeout)


@dataclass
class _SocketEntry:
    owner: FdLease[_SocketGraph]
    created_at: float


def _close(graph: _SocketGraph) -> FdCloseOutcome:
    with graph.lock:
        if graph.connection is not None:
            try:
                if graph.io is not None:
                    graph.io.close()
                else:
                    graph.connection.close()
            except Exception as exc:
                # Keep the uncertain graph bound to its quarantined fd owner.
                return FdCloseOutcome.uncertain(f"WebSocket close failed: {type(exc).__name__}")
            graph.connection = None
            graph.io = None
    return FdCloseOutcome.detached()


@dataclass
class ResponsesWebSocketTransport:
    connector: Callable[[SDKTransportRequest], Any] = _connect
    clock: Callable[[], float] = time.monotonic
    native_port: WebSocketPort | None = field(default=None, kw_only=True)
    _connections: dict[tuple[str, ...], list[_SocketEntry]] = field(default_factory=dict, init=False, repr=False)
    _lock: RLock = field(default_factory=RLock, init=False, repr=False)

    def frames(self, request: SDKTransportRequest) -> Iterator[_JSONFrame]:
        if request.operation != "generate":
            raise ValueError("Responses WebSocket only supports generation")
        if request.wire_shape != WireShape.OPENAI_RESPONSE:
            raise ValueError("WebSocket transport requires openai_response")
        _websocket_url(request.base_url)
        if request.timeout_seconds <= 0:
            raise ValueError("WebSocket timeout must be positive")
        payload = {**thaw_json(request.payload), **thaw_json(request.extra_body)}
        for key in ("stream", "background", "previous_response_id"):
            payload.pop(key, None)
        payload["type"] = "response.create"
        full_message = json.dumps(payload, ensure_ascii=False, separators=(",", ":"))
        control = request.stream_control
        if control is not None:
            control.raise_if_cancelled()
        key, entry, capability = self._acquire(request)
        completed = False
        send_attempted = False
        try:
            if control is not None:
                control.bind(capability)
                control.raise_if_cancelled()
            capability.call_sync(lambda graph: self._ensure_connection(graph, request))
            if control is not None:
                control.raise_if_cancelled()
            # A failed write can have reached the provider. Do not turn an
            # ambiguous send/receive failure into a retryable connection error.
            prefix = request.response_prefix
            chained = prefix is not None and capability.call_sync(lambda graph: prefix.response_id == graph.last_response_id)
            message = full_message
            if chained:
                message = json.dumps({**payload, "previous_response_id": prefix.response_id,
                                      "input": payload["input"][prefix.length:]}, ensure_ascii=False, separators=(",", ":"))
            send_attempted = True
            if control is not None:
                control.mark_provider_started()
            if request.on_wire_send:
                request.on_wire_send(chained, len(message.encode()))
            capability.call_sync(lambda graph: graph.send(message, request.timeout_seconds))
            if request.on_submitted is not None:
                request.on_submitted()
            deadline = self.clock() + request.timeout_seconds
            sequence = 0
            while True:
                if control is not None:
                    control.raise_if_cancelled()
                remaining = deadline - self.clock()
                if remaining <= 0:
                    raise TimeoutError("Responses WebSocket response timed out")
                try:
                    raw = capability.call_sync(
                        lambda graph: graph.receive(remaining)
                    )
                except TimeoutError:
                    continue
                if control is not None:
                    control.touch_network()
                deadline = self.clock() + request.timeout_seconds
                event = json.loads(raw)
                if not isinstance(event, dict) or not isinstance(event.get("type"), str):
                    raise ValueError("WebSocket frame is missing an event type")
                if (chained and sequence == 0 and event["type"] == "error" and
                        (event.get("error") or event).get("code") == "previous_response_not_found"):
                    chained = False
                    if control:
                        control.raise_if_cancelled()
                    if request.on_wire_send:
                        request.on_wire_send(False, len(full_message.encode()))
                    capability.call_sync(lambda graph: graph.send(full_message, request.timeout_seconds))
                    continue
                terminal = event["type"] in _TERMINAL_EVENTS
                completed = event["type"] == "response.completed"
                if completed:
                    def remember(graph: _SocketGraph) -> None:
                        graph.last_response_id = event.get("response", {}).get("id", "")
                    capability.call_sync(remember)
                yield _JSONFrame(sequence, event)
                sequence += 1
                if terminal:
                    return
        except (LLMHTTPTransportError, FdLeaseCancelledError):
            raise
        except Exception as exc:
            if control is not None:
                control.raise_if_cancelled()
            if send_attempted:
                raise LLMProviderStartedError(
                    f"WebSocket interrupted after send began ({type(exc).__name__})."
                ) from exc
            raise LLMTransportError(f"Responses WebSocket connection failed ({type(exc).__name__})") from exc
        finally:
            try:
                capability.release_sync(reuse=completed)
            finally:
                if control is not None:
                    control.unbind(capability)
                self._settle(key, entry)

    def _ensure_connection(self, graph: _SocketGraph, request: SDKTransportRequest) -> None:
        if graph.connection is not None:
            return
        if self.native_port is None:
            raw = self.connector(request)
            graph.connection = raw
            graph.io = _LegacySocket(raw)
            return
        # Publish the staged handle before opening: a cancellation during
        # DNS/upgrade reaches the native operation instead of polling Python.
        with graph.lock:
            connection = self.native_port.stage(WebSocketConnect(
                _websocket_url(request.base_url),
                (("Authorization", ("Bearer " + request.api_key).encode()),) if request.api_key else (),
                max(1, round(min(10.0, request.timeout_seconds) * 1000)),
            ))
            graph.connection = connection
            graph.io = connection
            if graph.cancelled:
                connection.cancel()
        try:
            connection.open()
        except WebSocketUpgradeRejected as exc:
            payload: Any = None
            if exc.body_complete:
                try:
                    payload = json.loads(exc.body)
                except (ValueError, TypeError, UnicodeError):
                    pass
            if not isinstance(payload, dict):
                payload = {"error": {"code": "request_failed", "message": "WebSocket upgrade rejected"}}
            headers = {name.lower(): value.decode("utf-8", "replace") for name, value in exc.headers}
            raise LLMHTTPTransportError(payload, status=exc.status,
                request_id=headers.get("x-request-id") or headers.get("openai-request-id", "")) from exc

    def _acquire(self, request: SDKTransportRequest) -> tuple[tuple[str, ...], _SocketEntry, FdCapability[_SocketGraph]]:
        fingerprint = hashlib.sha256(request.api_key.encode()).hexdigest()
        key = (request.endpoint_id, str(request.payload.get("model") or ""), request.base_url,
               str(request.timeout_seconds), fingerprint)
        closing = []
        with self._lock:
            for old_key, entries in self._connections.items():
                for entry in entries:
                    if ((old_key[0] == key[0] and old_key != key)
                            or self.clock() - entry.created_at >= _CONNECTION_MAX_AGE):
                        if entry.owner.request_retire("connection_expired_or_reconfigured"):
                            closing.append(entry)
            self._discard_closed()
            entries = self._connections.setdefault(key, [])
            entry = None
            capability = None
            # Sequential turns prefer the most recently returned connection.
            for candidate in reversed(entries):
                if not candidate.owner.reusable:
                    continue
                lease = candidate.owner.acquire(operation_id=request.request_id, interrupt=(lambda g, _: g.interrupt()) if self.native_port else None)
                try:
                    usable = lease.call_sync(lambda graph: graph.is_open())
                except BaseException:
                    lease.release_sync(reuse=False)
                    raise
                if usable:
                    entry, capability = candidate, lease
                    break
                lease.release_sync(reuse=False)
            if entry is None:
                entry = _SocketEntry(FdLease(
                    resource_kind=f"llm.responses_websocket:{request.endpoint_id}",
                    _resource=_SocketGraph(), capacity=1,
                    closer_sync=_close, hard_closer_sync=_close,
                ), self.clock())
                entries.append(entry)
                capability = entry.owner.acquire(operation_id=request.request_id, interrupt=(lambda g, _: g.interrupt()) if self.native_port else None)
        for old_entry in closing:
            old_entry.owner.close_sync()
        assert capability is not None
        return key, entry, capability

    def _settle(self, key: tuple[str, ...], returned: _SocketEntry) -> None:
        closing = []
        with self._lock:
            entries = self._connections.get(key, [])
            if returned in entries and returned.owner.reusable:
                entries.remove(returned)
                entries.append(returned)
            idle = [entry for entry in self._connections.get(key, []) if entry.owner.reusable]
            # Concurrent requests have exclusive sockets. Keep one idle socket
            # once they finish, rather than retaining the peak fan-out forever.
            for entry in idle[:-1]:
                if entry.owner.request_retire("excess_idle_connection"):
                    closing.append(entry)
        for entry in closing:
            entry.owner.close_sync()
        with self._lock:
            self._discard_closed()

    def _discard_closed(self) -> None:
        for key, entries in tuple(self._connections.items()):
            remaining = [entry for entry in entries if not (entry.owner.closed or entry.owner.quarantined)]
            if remaining:
                self._connections[key] = remaining
            else:
                self._connections.pop(key, None)

    def _retire(self, reason: str, endpoint_id: str | None = None) -> None:
        closing = []
        with self._lock:
            for key, entries in self._connections.items():
                if key[0] == endpoint_id:
                    continue
                for entry in entries:
                    if entry.owner.request_retire(reason):
                        closing.append(entry)
        for entry in closing:
            entry.owner.close_sync()
        with self._lock:
            self._discard_closed()

    def activate_endpoint(self, endpoint_id: str) -> None:
        self._retire("endpoint_deactivated", endpoint_id=str(endpoint_id or ""))

    def close(self) -> None:
        self._retire("transport_close")
