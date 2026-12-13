"""Owner-local contract for delivered dialogue fragments, not model output."""
from __future__ import annotations

from typing import Protocol, cast

from pal.foundation.native_contracts import bind_native_factory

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
    factory = bind_native_factory(lambda: ((native.REPLY_STREAM_ENABLED,), native.ReplyStream),
                                  (1,), "native resident reply stream contract unavailable")
    return factory(1)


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
