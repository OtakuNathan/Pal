"""Transitional provider-neutral native HTTP compatibility port.

All networking is owned by the native Resident FF loop. Blocking observations
are consumed by the existing compatibility worker, not the resident reducer.
The Portal envelope is not a provider payload or a provider-specific contract.
"""
from __future__ import annotations

from collections.abc import Generator
import json
import sys
from threading import RLock
from typing import Any, Protocol

from pal.foundation.fd_lease import FdCloseOutcome, FdLease
from pal.foundation.http_contracts import (
    CancellationPort, FailureExtent, Framing, HttpActivity, HttpChunk, HttpHead,
    HttpObservation, HttpRequest, HttpTransportError, ReceivedFraming, SseEvent, TimeoutMode,
)


_HttpWire = tuple[str, str, tuple[tuple[str, bytes], ...], bytes | None, int, int, int, int]
_IdleHttpWire = tuple[str, str, tuple[tuple[str, bytes], ...], bytes | None, int, int, int, int, int]


class NativeHttpSessionPort(Protocol):
    def http_enabled(self) -> bool: ...
    def transport_values_enabled(self) -> bool: ...
    def http_idle_timeout_enabled(self) -> bool: ...
    def http_submit_value(self, pool: str, request: _HttpWire | _IdleHttpWire) -> str: ...
    def http_next_value(self, request: str) -> tuple[int, Any]: ...
    def http_open_pool(self, direct: bool, ca: str) -> str: ...
    def http_submit(self, pool: str, request: str) -> str: ...
    def http_next(self, request: str) -> str: ...
    def http_cancel(self, request: str) -> bool: ...
    def http_close(self, request: str) -> bool: ...
    def http_retire(self, pool: str) -> bool: ...


_EXTENTS = (FailureExtent.NOT_CONNECTED, FailureExtent.UNKNOWN, FailureExtent.HEADERS_RECEIVED)
_REASONS = ("invalid_request", "unavailable", "closed", "limit", "network", "protocol", "timeout", "internal")


def _failure(value: dict[str, Any]) -> HttpTransportError:
    return HttpTransportError(_EXTENTS[int(value["extent"])], _REASONS[int(value["code"])])


def _value_observation(value: tuple[int, Any]) -> HttpObservation | None:
    # The tags are the closed C++ Observation variant order.
    tag, payload = value
    match tag:
        case 0:
            status, headers, framing = payload
            return HttpHead(status, headers, (ReceivedFraming.BYTES, ReceivedFraming.SSE)[framing])
        case 1:
            return HttpChunk(payload)
        case 2:
            event, identity, raw, retry = payload
            return SseEvent(event, identity, raw.decode("utf-8"), retry)
        case 3:
            return HttpActivity()
        case 4:
            return None
        case 5:
            raise HttpTransportError(FailureExtent.UNKNOWN, "cancelled")
        case 6:
            kind, extent, _code = payload
            raise HttpTransportError(_EXTENTS[extent], _REASONS[kind])
        case _:
            raise HttpTransportError(FailureExtent.UNKNOWN, "invalid native observation")


class _Exchange:
    def __init__(self, port: NativeHttpSessionPort, identity: str, *, typed: bool):
        self.port, self.identity, self.typed = port, identity, typed

    def next(self) -> dict[str, Any] | tuple[int, Any]:
        if self.typed:
            value = self.port.http_next_value(self.identity)
            if not isinstance(value, tuple) or len(value) != 2:
                raise HttpTransportError(FailureExtent.UNKNOWN, "invalid native observation")
            return value
        legacy = json.loads(self.port.http_next(self.identity))
        if not isinstance(legacy, dict):
            raise HttpTransportError(FailureExtent.UNKNOWN, "invalid native observation")
        return legacy

    def cancel(self) -> None:
        self.port.http_cancel(self.identity)

    def close(self) -> FdCloseOutcome:
        if self.port.http_close(self.identity):
            return FdCloseOutcome.detached()
        return FdCloseOutcome.uncertain("native HTTP request did not join")


class NativeHttpTransport:
    def __init__(self, session: NativeHttpSessionPort, *, direct: bool = False, ca_bundle: str = ""):
        if not session.http_enabled():
            raise RuntimeError("native HTTP service is not built")
        self._session, self._direct, self._ca = session, direct, ca_bundle
        try:
            declaration = session.transport_values_enabled
        except AttributeError:
            self._typed = False  # original ABI-v2 transport
        else:
            self._typed = declaration()
        try:
            self._idle_timeout = self._typed and session.http_idle_timeout_enabled()
        except AttributeError:
            self._idle_timeout = False
        self._pools: set[NativeHttpPool] = set()
        self._lock = RLock()
        self._closed = False

    def open_pool(self) -> NativeHttpPool:
        with self._lock:
            if self._closed:
                raise HttpTransportError(FailureExtent.NOT_CONNECTED, "transport closed")
            try:
                identity = self._session.http_open_pool(self._direct, self._ca)
            except RuntimeError as exc:
                raise HttpTransportError(FailureExtent.NOT_CONNECTED, "pool admission refused") from exc
            try:
                pool = NativeHttpPool(self, identity)
                self._pools.add(pool)
                return pool
            except BaseException:
                self._session.http_retire(identity)
                raise

    def _detach(self, pool: NativeHttpPool) -> None:
        with self._lock:
            self._pools.discard(pool)

    def close(self) -> None:
        with self._lock:
            self._closed = True
            pools = tuple(self._pools)
        for pool in pools:
            pool.close()


class NativeHttpPool:
    def __init__(self, parent: NativeHttpTransport, identity: str):
        self._parent, self._identity = parent, identity
        self._lock = RLock()
        self._closed = False

    def close(self) -> None:
        with self._lock:
            if not self._closed:
                self._parent._session.http_retire(self._identity)
                self._closed = True
        self._parent._detach(self)

    def exchange(self, request: HttpRequest, *, cancellation: CancellationPort | None = None) -> Generator[HttpObservation, None, None]:
        if cancellation is not None:
            cancellation.raise_if_cancelled()
        typed = self._parent._typed
        port = self._parent._session
        max_event = min(request.max_response_bytes, 8 * 1024 * 1024)
        if request.timeout_mode is TimeoutMode.NETWORK_INACTIVITY and not self._parent._idle_timeout:
            raise HttpTransportError(FailureExtent.NOT_CONNECTED, "network inactivity deadline unsupported by native image")
        with self._lock:
            if self._closed:
                raise HttpTransportError(FailureExtent.NOT_CONNECTED, "pool closed")
            if typed:
                # Only the tiny admission identity is JSON. The owning
                # request and every response observation are typed values.
                wire_value: _HttpWire = (
                    request.method, request.url, request.headers, request.body,
                    {Framing.BYTES: 0, Framing.AUTO_SSE: 1}[request.framing],
                    request.timeout_ms, request.max_response_bytes, max_event,
                )
                if request.timeout_mode is TimeoutMode.NETWORK_INACTIVITY:
                    receipt = port.http_submit_value(self._identity, (*wire_value, 1))
                else:
                    receipt = port.http_submit_value(self._identity, wire_value)
            else:
                wire = json.dumps({
                    "method": request.method, "url": request.url,
                    "headers": [(name, value.hex()) for name, value in request.headers],
                    "body": None if request.body is None else request.body.hex(),
                    "framing": request.framing.value, "timeout_ms": request.timeout_ms,
                    "max_response_bytes": request.max_response_bytes, "max_event_bytes": max_event,
                }, separators=(",", ":"))
                receipt = port.http_submit(self._identity, wire)
            admitted = json.loads(receipt)
        if admitted["kind"] != "admitted":
            raise _failure(admitted)
        identity = admitted["request"]
        try:
            resource = _Exchange(port, identity, typed=typed)
            owner = FdLease(resource_kind="http.native", _resource=resource,
                            closer_sync=lambda x: x.close(), hard_closer_sync=lambda x: x.close())
            capability = owner.acquire(operation_id="http.exchange", interrupt=lambda x, reason: x.cancel())
        except BaseException:
            port.http_close(identity)
            raise
        bound = False
        try:
            if cancellation is not None:
                cancellation.bind(capability)
                bound = True
            while True:
                if cancellation is not None:
                    cancellation.raise_if_cancelled()
                value = capability.call_sync(lambda x: x.next())
                if cancellation is not None:
                    cancellation.raise_if_cancelled()
                if isinstance(value, tuple):
                    observation = _value_observation(value)
                    if observation is None:
                        return
                    yield observation
                    continue
                match value["kind"]:
                    case "head":
                        yield HttpHead(value["status"], tuple((n, bytes.fromhex(v)) for n, v in value["headers"]),
                                       ReceivedFraming(value["framing"]))
                    case "chunk":
                        yield HttpChunk(bytes.fromhex(value["bytes"]))
                    case "activity":
                        yield HttpActivity()
                    case "sse":
                        yield SseEvent(value["event"], value["id"], bytes.fromhex(value["data_hex"]).decode("utf-8"), value["retry_ms"])
                    case "end":
                        return
                    case "failure":
                        raise _failure(value)
                    case "cancelled":
                        raise HttpTransportError(FailureExtent.UNKNOWN, "cancelled")
                    case _:
                        raise HttpTransportError(FailureExtent.UNKNOWN, "invalid native observation")
        finally:
            try:
                primary_error = sys.exc_info()[0]
                outcome = capability.release_sync(reuse=False)
                if outcome is not None and not outcome.is_detached and primary_error is None:
                    raise HttpTransportError(FailureExtent.UNKNOWN, "native HTTP close unconfirmed")
            finally:
                if bound and cancellation is not None:
                    cancellation.unbind(capability)
