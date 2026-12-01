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
    CancellationPort, FailureExtent, HttpActivity, HttpChunk, HttpHead,
    HttpObservation, HttpRequest, HttpTransportError, ReceivedFraming, SseEvent,
)


class NativeHttpSessionPort(Protocol):
    def http_enabled(self) -> bool: ...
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


class _Exchange:
    def __init__(self, port: NativeHttpSessionPort, identity: str):
        self.port, self.identity = port, identity

    def next(self) -> dict[str, Any]:
        value = json.loads(self.port.http_next(self.identity))
        if not isinstance(value, dict):
            raise HttpTransportError(FailureExtent.UNKNOWN, "invalid native observation")
        return value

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
        wire = json.dumps({
            "method": request.method, "url": request.url,
            "headers": [(name, value.hex()) for name, value in request.headers],
            "body": None if request.body is None else request.body.hex(),
            "framing": request.framing.value, "timeout_ms": request.timeout_ms,
            "max_response_bytes": request.max_response_bytes, "max_event_bytes": min(request.max_response_bytes, 8 * 1024 * 1024),
        }, separators=(",", ":"))
        port = self._parent._session
        with self._lock:
            if self._closed:
                raise HttpTransportError(FailureExtent.NOT_CONNECTED, "pool closed")
            admitted = json.loads(port.http_submit(self._identity, wire))
        if admitted["kind"] != "admitted":
            raise _failure(admitted)
        identity = admitted["request"]
        try:
            resource = _Exchange(port, identity)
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
