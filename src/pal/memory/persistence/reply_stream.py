"""Owner-local contract for delivered dialogue fragments, not model output."""
from __future__ import annotations

from typing import Protocol, cast

# Turn ID, text, timestamp. A take consumes pending text and returns
# (body, first-fragment timestamp), or the supplied terminal values.
Input = tuple[str, str, str]
Reply = tuple[str, str]


class ReplyStreamPort(Protocol):
    def append(self, value: Input) -> None: ...
    def take(self, value: Input) -> Reply: ...
    def pending(self) -> tuple[str, ...]: ...
    def clear(self) -> None: ...


class NativeReplyStreamModule(Protocol):
    REPLY_STREAM_ENABLED: int
    def ReplyStream(self, stream_hint: int) -> ReplyStreamPort: ...


def native_reply_stream(module: object) -> ReplyStreamPort:
    native = cast(NativeReplyStreamModule, module)
    if getattr(native, "REPLY_STREAM_ENABLED", 0) != 1:
        raise RuntimeError("native resident reply stream contract unavailable")
    return native.ReplyStream(1)


class PortableReplyStream:
    """Portable resident's original aggregation semantics."""

    def __init__(self) -> None:
        self._streams: dict[str, Reply] = {}

    def append(self, value: Input) -> None:
        turn, text, timestamp = value
        if text:
            previous, first = self._streams.get(turn, ("", timestamp))
            self._streams[turn] = (previous + text, first)

    def take(self, value: Input) -> Reply:
        turn, text, timestamp = value
        previous, first = self._streams.pop(turn, ("", timestamp))
        return text or previous, first

    def pending(self) -> tuple[str, ...]:
        return tuple(self._streams)

    def clear(self) -> None:
        self._streams.clear()
