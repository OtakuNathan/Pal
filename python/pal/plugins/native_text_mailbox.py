"""Single-flight text exchange between the facet loop and the Portal lane."""
from __future__ import annotations

import asyncio
import socket
from uuid import uuid4

from pal.foundation.workers import join_owned_task
from pal.plugins.native_text import NativeTextRun, TextInvocationError, TextRequestWire, TextResultWire


# Each run owns its sockets. Only a wake byte crosses the descriptor.
# Portal takes the value once and returns the matching receipt to the facet loop.
_runs: dict[str, NativeTextMailbox] = {}


class NativeTextMailbox:
    def __init__(self, default: str | None, captures: tuple[tuple[str, str], ...], *,
                 loan: tuple[str, int, int] | None = None):
        self._loop = asyncio.get_running_loop()
        self.token = loan[0] if loan else uuid4().hex
        if (type(self.token) is not str or len(self.token) != 32 or self.token in _runs
                or any(c not in "0123456789abcdef" for c in self.token)):
            raise ValueError("invalid text session identity")
        self.model = NativeTextRun(default, captures, self._exchange)
        self._pending: tuple[str, TextRequestWire] | None = None
        self._active: asyncio.Future[TextResultWire] | None = None
        self._claims: dict[str, asyncio.Future[TextResultWire]] = {}
        if loan is None:
            self._reader, self._writer = socket.socketpair()
        else:
            # Native owns the originals until the worker returns. The watcher
            # waits for EOF even if the action fails before its first request.
            _, reader, writer = loan
            if type(reader) is not int or type(writer) is not int or reader == writer or min(reader, writer) < 0:
                raise ValueError("invalid text session descriptors")
            self._reader = socket.fromfd(reader, socket.AF_UNIX, socket.SOCK_STREAM)
            try:
                self._writer = socket.fromfd(writer, socket.AF_UNIX, socket.SOCK_STREAM)
            except BaseException:
                self._reader.close()
                raise
        try:
            self._reader.setblocking(False)
            self._writer.setblocking(False)
            self._loop.add_reader(self._writer.fileno(), self._transport_lost)
        except BaseException:
            self._reader.close()
            self._writer.close()
            raise
        _runs[self.token] = self

    def _transport_lost(self) -> None:
        # The native watcher never sends data. A reverse wake means the
        # exchange failed and no further Portal settlement can be promised.
        self._loop.remove_reader(self._writer.fileno())
        self.model.retire()
        _runs.pop(self.token, None)
        self._pending = None
        self._claims.clear()
        if self._active is not None and not self._active.done():
            self._active.set_result(("failure", "unknown", "transport", "text exchange disconnected"))

    @property
    def descriptor(self) -> int:
        return self._reader.fileno()

    async def _exchange(self, request: TextRequestWire) -> TextResultWire:
        if asyncio.get_running_loop() is not self._loop or _runs.get(self.token) is not self:
            raise TextInvocationError("not_submitted", "closed", "text run unavailable")
        if self._active is not None:
            raise TextInvocationError("not_submitted", "busy", "text operation outstanding")
        ticket = uuid4().hex
        reply: asyncio.Future[TextResultWire] = self._loop.create_future()
        self._active = reply
        self._pending = (ticket, request)
        try:
            if self._writer.send(b"T") != 1:
                raise OSError("missing text notification")
        except OSError as error:
            self._pending = None
            self._active = None
            raise TextInvocationError("not_submitted", "transport", "text notification failed") from error

        async def joined() -> TextResultWire:
            return await reply

        try:
            return await join_owned_task(self._loop.create_task(joined()))
        finally:
            self._active = None

    def close(self) -> None:
        if asyncio.get_running_loop() is not self._loop:
            raise RuntimeError("wrong text owner")
        self.model.retire()
        if self._active is not None:
            raise RuntimeError("text operation outstanding")
        _runs.pop(self.token, None)
        if self._writer.fileno() >= 0:
            self._loop.remove_reader(self._writer.fileno())
        self._reader.close()
        self._writer.close()


def take_text_request(token: str) -> tuple[str, TextRequestWire]:
    """One Portal consumer on the registered descriptor's readable callback."""
    run = _runs[token]
    if run._reader.recv(1) != b"T" or run._pending is None:
        raise RuntimeError("missing text request")
    value, run._pending = run._pending, None
    if run._active is None:
        raise RuntimeError("missing text waiter")
    run._claims[value[0]] = run._active
    return value


def settle_text_request(token: str, ticket: str, result: TextResultWire) -> int:
    try:
        run = _runs.get(token)
        if run is None or run._pending is not None:
            return 0
        reply = run._claims.pop(ticket, None)
        if reply is None:
            return 0

        def deliver() -> None:
            if not reply.done():
                reply.set_result(result)

        run._loop.call_soon_threadsafe(deliver)
        return 1
    except Exception:
        return 0
