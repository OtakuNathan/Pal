"""Private Bunshin attachment requests. No role inherits this capability."""
from __future__ import annotations

import asyncio
import io
import socket
from collections.abc import Awaitable, Callable
from typing import Any

from pal.foundation.sidecar import (
    MAX_SIDECAR_FRAME_BYTES,
    SIDECAR_READ_CHUNK_BYTES,
    pack_sidecar_message,
    read_sidecar_message_sync,
)


SkillView = Callable[[], Awaitable[list[list[str]] | None]]
READ_PACKET_BYTES = 1024
_CONTINUE = b"+"


class IncompleteRoleRequest(ValueError):
    def __init__(self, received: int, expected: int):
        super().__init__(f"Bunshin read request truncated ({received}/{expected} bytes)")


async def receive_role_request(client: socket.socket, packet: bytes) -> dict[str, Any]:
    """A request and its reply fd arrive together. Only large frames use a tail."""
    if len(packet) < 4:
        raise IncompleteRoleRequest(len(packet), 4)
    total = 4 + int.from_bytes(packet[:4], "big")
    if total > MAX_SIDECAR_FRAME_BYTES + 4 or len(packet) > total:
        raise ValueError("invalid Bunshin read frame length")
    if len(packet) < min(READ_PACKET_BYTES, total):
        raise IncompleteRoleRequest(len(packet), min(READ_PACKET_BYTES, total))
    frame = io.BytesIO(packet)
    if total > len(packet):
        # The receiver owns the stream before any bytes can be queued on it.
        loop = asyncio.get_running_loop()
        frame.seek(len(packet))
        await loop.sock_sendall(client, _CONTINUE)
        while frame.tell() < total:
            chunk = await loop.sock_recv(client, min(SIDECAR_READ_CHUNK_BYTES, total - frame.tell()))
            if not chunk:
                raise IncompleteRoleRequest(frame.tell(), total)
            frame.write(chunk)
        frame.seek(0)
    return read_sidecar_message_sync(frame)


class RoleReads:
    def __init__(self, fd: int):
        self._requests = socket.socket(fileno=fd)
        self._requests.set_inheritable(False)
        if self._requests.family != socket.AF_UNIX or self._requests.type != socket.SOCK_DGRAM:
            self.close()
            raise ValueError("invalid Bunshin service channel")
        self._requests.settimeout(5)

    def request(self, operation: str, args: dict[str, Any]) -> dict[str, Any]:
        frame = pack_sidecar_message({"operation": operation, "arguments": args})
        packet = frame[:READ_PACKET_BYTES]
        local, remote = socket.socketpair()
        with local:
            with remote:
                local.settimeout(60)
                if socket.send_fds(self._requests, [packet], [remote.fileno()]) != len(packet):
                    raise ConnectionError("Bunshin read request not delivered")
            if len(packet) < len(frame):
                if local.recv(1) != _CONTINUE:
                    raise ConnectionError("Bunshin read stream not admitted")
                local.sendall(memoryview(frame)[len(packet):])
            with local.makefile("rb") as stream:
                receipt = read_sidecar_message_sync(stream)
        if receipt.get("error") == "incomplete_request":
            raise ConnectionError(f"{operation} request was incomplete. Check the local Bunshin read channel.")
        if receipt.get("ok") is not True or type(receipt.get("result")) is not dict:
            raise RuntimeError(f"{operation} unavailable. Inspect the provider and its Bunshin grant.")
        return receipt["result"]

    async def skill_view(self) -> list[list[str]] | None:
        value = await asyncio.to_thread(self.request, "role_view", {})
        if value == {"granted": False}:
            return None
        if set(value) != {"rows"} or not isinstance(value["rows"], list):
            raise ValueError("Malformed skill view")
        return value["rows"]

    def close(self) -> None:
        self._requests.close()
