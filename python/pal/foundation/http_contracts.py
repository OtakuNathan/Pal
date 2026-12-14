"""Provider-neutral HTTP and SSE boundary for the pilot.

The caller owns method, address, byte-valued headers/body, framing, and limits.
The receiver never knows a provider/model/operation or interprets payloads.
"""
from __future__ import annotations

from collections.abc import Iterator
from dataclasses import dataclass
from enum import StrEnum
from typing import Any, Protocol


class Framing(StrEnum):
    BYTES = "bytes"
    AUTO_SSE = "auto_sse"  # decode only the standard text/event-stream media type


class TimeoutMode(StrEnum):
    TOTAL = "total"
    NETWORK_INACTIVITY = "network_inactivity"


class ReceivedFraming(StrEnum):
    BYTES = "bytes"
    SSE = "sse"


class FailureExtent(StrEnum):
    NOT_CONNECTED = "not_connected"
    UNKNOWN = "unknown"
    HEADERS_RECEIVED = "headers_received"


@dataclass(frozen=True)
class HttpRequest:
    method: str
    url: str
    headers: tuple[tuple[str, bytes], ...]
    body: bytes | None
    framing: Framing
    timeout_ms: int
    max_response_bytes: int
    timeout_mode: TimeoutMode = TimeoutMode.TOTAL


@dataclass(frozen=True)
class HttpHead:
    status: int
    headers: tuple[tuple[str, bytes], ...]
    framing: ReceivedFraming


@dataclass(frozen=True)
class HttpChunk:
    data: bytes


@dataclass(frozen=True)
class SseEvent:
    event: str
    id: str
    data: str
    retry_ms: int | None


@dataclass(frozen=True)
class HttpActivity:
    """Bytes arrived even though no complete SSE event is available yet."""


HttpObservation = HttpHead | HttpChunk | SseEvent | HttpActivity


class HttpTransportError(RuntimeError):
    def __init__(self, extent: FailureExtent, reason: str) -> None:
        self.extent, self.reason = extent, reason
        super().__init__(f"HTTP transport failed: {reason} ({extent.value})")


class CancellationPort(Protocol):
    def bind(self, capability: Any) -> None: ...
    def unbind(self, capability: Any) -> None: ...
    def raise_if_cancelled(self) -> None: ...


class HttpExchange(Protocol):
    """An owning iterator: early consumer termination must join its exchange."""
    def __iter__(self) -> Iterator[HttpObservation]: ...
    def __next__(self) -> HttpObservation: ...
    def close(self) -> None: ...


class HttpConnectionPool(Protocol):
    """An owned, permanently retireable pool; issued exchanges retain their lease."""
    def exchange(self, request: HttpRequest, *, cancellation: CancellationPort | None = None) -> HttpExchange: ...
    def close(self) -> None: ...


class HttpPort(Protocol):
    def open_pool(self) -> HttpConnectionPool: ...
    def close(self) -> None: ...
