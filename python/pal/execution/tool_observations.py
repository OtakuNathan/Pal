"""Origin-bound follow-ups from installed tool providers to the resident.

The socket carries readiness only. Portal transfers the immutable packet and
settles its claim. Only the host can supply the original delivery route.
"""
from __future__ import annotations

import asyncio
from collections import deque
import socket
import threading
import uuid
from typing import Callable, Awaitable

Route = tuple[str, str, str, str]
Packet = tuple[str, str, str, str, str, str, str]


class ToolObservations:
    def __init__(self) -> None:
        self.token = uuid.uuid4().hex
        self.reader, self.writer = socket.socketpair()
        self.reader.setblocking(False)
        self.writer.setblocking(False)
        self.lock = threading.Lock()
        self.pending: deque[Packet] = deque()
        self.receipts: dict[str, asyncio.Future[int]] = {}
        self.claimed: str | None = None
        self.closed = False

    def bind(self, route: Route) -> Callable[[str], Awaitable[int]]:
        async def submit(text: str) -> int:
            if not text or "\0" in text or len(text.encode()) > 1024 * 1024:
                raise ValueError("invalid tool observation")
            claim = uuid.uuid4().hex
            packet = (claim, "tool-" + claim, text, *route)
            receipt = asyncio.get_running_loop().create_future()
            with self.lock:
                if self.closed or len(self.receipts) >= 64:
                    raise RuntimeError("tool observation queue unavailable")
                # A single edge suffices while the queue remains nonempty.
                if not self.pending and self.writer.send(b"1") != 1:
                    raise RuntimeError("tool observation wake failed")
                self.receipts[claim] = receipt
                self.pending.append(packet)
            return await receipt
        return submit

    def take(self) -> int | Packet:
        with self.lock:
            if self.closed or self.claimed:
                return 3
            while self.pending:
                packet = self.pending.popleft()
                if not self.pending and self.reader.recv(1) != b"1":
                    return 3
                key = packet[0]
                if self.receipts[key].cancelled():
                    del self.receipts[key]
                    continue
                self.claimed = key
                return packet
            return 0

    def settle(self, claim: str, disposition: int) -> int:
        with self.lock:
            if self.closed or claim != self.claimed or disposition not in (1, 2, 3):
                return 3
            self.claimed = None
            receipt = self.receipts.pop(claim)
        def complete() -> None:
            if not receipt.done():
                receipt.set_result(disposition)
        receipt.get_loop().call_soon_threadsafe(complete)
        return 1

    def close(self) -> None:
        with self.lock:
            self.closed = True
            self.reader.close()
            self.writer.close()
            self.pending.clear()
            for receipt in self.receipts.values():
                if not receipt.done():
                    receipt.cancel()
            self.receipts.clear()
