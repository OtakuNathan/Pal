"""Manager-side requests on the attachment's single inherited read stream."""
from __future__ import annotations

import asyncio
import socket
from collections.abc import Awaitable, Callable
from typing import Any

from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message


SkillView = Callable[[], Awaitable[list[list[str]] | None]]
MAX_PENDING_READS = 16


class RoleReads:
    """One Manager loop owns all request writes and one reply reader."""

    @classmethod
    async def open(cls, fd: int) -> RoleReads:
        channel = socket.socket(fileno=fd)
        try:
            channel.set_inheritable(False)
            if channel.family != socket.AF_UNIX or channel.type != socket.SOCK_STREAM:
                raise ValueError("invalid Bunshin service channel")
            reader, writer = await asyncio.open_connection(sock=channel)
        except BaseException:
            channel.close()
            raise
        return cls(reader, writer)

    def __init__(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter):
        self._writer = writer
        self._serial = 0
        self._pending: dict[int, asyncio.Future[dict[str, Any] | None]] = {}
        self._failure: str | None = None
        self._receiver = asyncio.create_task(self._receive(reader), name="bunshin-read-replies")

    def _disconnect(self, reason: str) -> None:
        if self._failure is not None:
            return
        self._failure = reason
        self._writer.transport.abort()
        for waiter in self._pending.values():
            if not waiter.done():
                waiter.set_result(None)
        self._pending.clear()

    async def _receive(self, reader: asyncio.StreamReader) -> None:
        try:
            while True:
                receipt = await read_sidecar_message(reader)
                serial = receipt.get("id")
                if type(serial) is not int or serial not in self._pending:
                    self._disconnect("unexpected Bunshin read receipt")
                    return
                waiter = self._pending.pop(serial)
                # A cancelled caller retains its slot until the original receipt
                # arrives. Never give that receipt to a later request.
                if not waiter.cancelled():
                    waiter.set_result(receipt)
        except asyncio.IncompleteReadError:
            self._disconnect("Bunshin read channel closed before a complete receipt")
        except Exception as error:
            self._disconnect(f"Bunshin read channel failed ({type(error).__name__})")

    async def request(self, operation: str, args: dict[str, Any]) -> dict[str, Any]:
        if self._failure is not None:
            raise ConnectionError(self._failure)
        if len(self._pending) >= MAX_PENDING_READS:
            raise RuntimeError("Bunshin read channel busy. Wait for an outstanding read to finish.")
        serial = self._serial + 1
        frame = pack_sidecar_message({"id": serial, "operation": operation, "arguments": args})
        self._serial = serial
        waiter = self._pending[serial] = asyncio.get_running_loop().create_future()
        try:
            # Register and enqueue one entire frame before yielding the loop.
            self._writer.write(frame)
            async with asyncio.timeout(60):
                await self._writer.drain()
                receipt = await waiter
        except asyncio.CancelledError:
            waiter.cancel()
            raise
        except (OSError, RuntimeError) as error:
            self._disconnect(f"Bunshin read transport failed ({type(error).__name__})")
            raise ConnectionError(self._failure) from error
        if receipt is None:
            raise ConnectionError(self._failure)
        if receipt.get("ok") is not True or type(receipt.get("result")) is not dict:
            raise RuntimeError(f"{operation} unavailable. Inspect the provider and its Bunshin grant.")
        return receipt["result"]

    async def skill_view(self) -> list[list[str]] | None:
        value = await self.request("role_view", {})
        if value == {"granted": False}:
            return None
        if set(value) != {"rows"} or not isinstance(value["rows"], list):
            raise ValueError("Malformed skill view")
        return value["rows"]

    async def close(self) -> None:
        self._disconnect("Bunshin read channel closed")
        self._receiver.cancel()
        await asyncio.gather(self._receiver, return_exceptions=True)
