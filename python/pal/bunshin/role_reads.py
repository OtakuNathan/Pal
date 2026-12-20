"""Private Bunshin attachment requests. No role inherits this capability."""
from __future__ import annotations

import asyncio
import socket
from collections.abc import Awaitable, Callable
from typing import Any

from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message_sync


SkillView = Callable[[], Awaitable[list[list[str]] | None]]


class RoleReads:
    def __init__(self, fd: int):
        self._requests = socket.socket(fileno=fd)
        self._requests.set_inheritable(False)
        if self._requests.family != socket.AF_UNIX or self._requests.type != socket.SOCK_DGRAM:
            self.close()
            raise ValueError("invalid Bunshin service channel")
        self._requests.settimeout(5)

    def request(self, operation: str, args: dict[str, Any]) -> dict[str, Any]:
        # A dedicated reply stream keeps concurrent workers independent. The
        # shared endpoint transports a fixed one-byte tag and one descriptor.
        local, remote = socket.socketpair()
        with local:
            with remote:
                if socket.send_fds(self._requests, [b"R"], [remote.fileno()]) != 1:
                    raise ConnectionError("Bunshin read request not delivered")
            local.settimeout(60)
            local.sendall(pack_sidecar_message({"operation": operation, "arguments": args}))
            with local.makefile("rb") as stream:
                receipt = read_sidecar_message_sync(stream)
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
