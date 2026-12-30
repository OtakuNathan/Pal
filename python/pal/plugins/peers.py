"""Direct capability streams between two authenticated plugin attachments."""
from __future__ import annotations

import asyncio
import json
import os
import socket
import struct
import sys
from typing import Awaitable, Callable

import _pal_sidecar as rpc

Service = Callable[[str, bytes], Awaitable[bytes]]


async def frame(reader: asyncio.StreamReader) -> bytes:
    head = await reader.readexactly(32)
    size, = struct.unpack_from("<I", head, 20)
    if size > 2 * 1024 * 1024 - 32:
        raise ValueError("Invalid Portal frame size")
    return head + await reader.readexactly(size)


_CHUNK = 512 * 1024
_LIMIT = 32 * 1024 * 1024


def chunks(data: bytes, *, limit: int = _LIMIT):
    if not isinstance(data, bytes) or len(data) > limit:
        raise ValueError(f"Peer message exceeds {limit} bytes")
    for at in range(0, max(len(data), 1), _CHUNK):
        yield (b"\x01" if at + _CHUNK >= len(data) else b"\x00") + data[at:at + _CHUNK]


def append(buffer: bytearray, part: bytes) -> bool:
    if (not part or part[0] not in (0, 1) or len(part) > _CHUNK + 1 or
            (not part[0] and len(part) != _CHUNK + 1) or len(buffer) + len(part) > _LIMIT + 1):
        raise ValueError("Invalid service fragment")
    buffer.extend(part[1:])
    return bool(part[0])


class Client:
    """Single writer per stream, bounded ingress and no replay across links."""
    def __init__(self, link, reader, writer):
        self.link = link
        self.reader = reader
        self.writer = writer
        self.waiters = 0
        self._serial = 0
        self._owner = asyncio.Lock()

    async def call(self, payload: bytes, *, timeout: float = 15.0) -> bytes:
        if self.waiters >= 28:
            raise BufferError("Service queue full")
        self.waiters += 1
        try:
            async with asyncio.timeout(timeout), self._owner:
                if self.writer.is_closing() or self.reader.at_eof():
                    raise ConnectionError("Service retired before submission")
                self._serial += 1
                try:
                    for part in chunks(payload):
                        self.writer.write(rpc.peer_request(self.link, self._serial, part))
                        await self.writer.drain()
                    message = bytearray()
                    while True:
                        accepted, body = rpc.peer_receipt(self.link, self._serial, await frame(self.reader))
                        if not accepted or append(message, body):
                            break
                except BaseException:
                    self.writer.close()
                    raise
                if not accepted:
                    raise RuntimeError("Peer did not confirm execution. Verify its state before retrying")
                return bytes(message)
        finally:
            self.waiters -= 1


class Peers:
    def __init__(self, name: str):
        self.name = name
        self.services: dict[str, Service] = {}
        self.required: set[str] = set()
        self.clients: dict[tuple[str, str], Client] = {}
        self.servers: dict[tuple[str, str, int], tuple[asyncio.StreamWriter, asyncio.Task]] = {}
        self.receiving = 0
        self._last_request: float | None = None
        self._port: socket.socket | None = None
        self._attachment = 0
        self._writer: asyncio.StreamWriter | None = None
        self._loop: asyncio.AbstractEventLoop | None = None
        self._last = 0
        self._admission: tuple[int, asyncio.Future[bool]] | None = None
        self._requests: dict[int, asyncio.Future[bool]] = {}
        self._acquiring: dict[str, asyncio.Lock] = {}

    def bind(self, attachment: int, writer: asyncio.StreamWriter) -> None:
        self._attachment = attachment
        self._writer = writer
        self._loop = asyncio.get_running_loop()

    def disconnect(self) -> None:
        if self._writer is not None:
            self._writer.close()

    async def post_event(self, payload: bytes) -> bool:
        """One reverse transfer per attachment. Admission precedes business settlement."""
        writer = self._writer
        if writer is None or writer.is_closing():
            raise ConnectionError("Event stream unavailable")
        if self._admission is not None:
            raise RuntimeError("Concurrent device event")
        for part in chunks(payload):
            self._last += 1
            ticket = self._last
            answer = asyncio.get_running_loop().create_future()
            self._admission = ticket, answer
            try:
                writer.write(rpc.post_event(self._attachment, ticket, part))
                async with asyncio.timeout(30):
                    await writer.drain()
                    if not await answer:
                        return False
            finally:
                self._admission = None
        return True

    def event_receipt(self, frame: bytes) -> None:
        if self._admission is None:
            raise ValueError("Unexpected reverse receipt")
        serial, future = self._admission
        ok, extra = rpc.event_receipt(self._attachment, serial, frame)
        if extra or future.done():
            raise ValueError("Invalid event admission")
        future.set_result(ok)

    async def acquire(self, service: str) -> Client:
        """Request an optional capability by name. Business bytes never enter this stream."""
        if service not in self.required:
            raise PermissionError("Undeclared peer service")
        async with asyncio.timeout(20), self._acquiring.setdefault(service, asyncio.Lock()):
            try:
                return self.client(service)
            except LookupError:
                pass
            if self._writer is None or self._writer.is_closing():
                raise ConnectionError("Service directory closed")
            if len(self._requests) >= 8:
                raise BufferError("Too many pending peer service requests")
            self._last += 1
            ticket = self._last
            answer = self._requests[ticket] = asyncio.get_running_loop().create_future()
            try:
                self._writer.write(rpc.acquire(self._attachment, ticket, service.encode("ascii")))
                await self._writer.drain()
                if not await answer:
                    raise LookupError("Peer service unavailable or not granted")
                return self.client(service)
            finally:
                self._requests.pop(ticket, None)

    async def call(self, service: str, payload: bytes) -> bytes:
        """Physical endpoints have their own loop. Keep all streams on the SDK loop."""
        if self._loop is None or self._loop.is_closed():
            raise ConnectionError("Peer directory unavailable")
        if self._loop is not asyncio.get_running_loop():
            result = asyncio.run_coroutine_threadsafe(self.call(service, payload), self._loop)
            return await asyncio.wrap_future(result)
        return await (await self.acquire(service)).call(payload)

    def declare(self):
        claims = {}
        if self.services:
            claims["provides"] = sorted(self.services)
        if self.required:
            claims["consumes"] = sorted(self.required)
        return claims

    def client(self, service: str, provider: str = "") -> Client:
        candidates = [c for (key, name), c in self.clients.items()
                      if key == service and (not provider or provider == name)
                      and not c.reader.at_eof() and not c.writer.is_closing()]
        if len(candidates) != 1:
            raise LookupError("Service missing or ambiguous")
        return candidates[0]

    def idle(self, quiet: int = 0) -> bool:
        if quiet and self._last_request is not None and asyncio.get_running_loop().time() - self._last_request < quiet:
            return False
        return self._admission is None and not self._requests and not self.receiving and not any(c.waiters for c in self.clients.values())

    async def _serve(self, service, name, link, reader, writer):
        last = 0
        try:
            while True:
                method, scope, serial, payload = rpc.unpack(await frame(reader))
                if method != rpc.Peer or scope != link or serial <= last:
                    return
                last = serial
                self.receiving += 1
                try:
                    message = bytearray()
                    async with asyncio.timeout(15):
                        while not append(message, payload):
                            method, scope, serial, payload = rpc.unpack(await frame(reader))
                            if method != rpc.Peer or scope != link or serial != last:
                                return
                    try:
                        body = await self.services[service](name, bytes(message))
                        for part in chunks(body):
                            writer.write(rpc.respond(method, link, serial, True, part))
                            await writer.drain()
                    except Exception as error:
                        writer.write(rpc.respond(method, link, serial, False, type(error).__name__.encode()))
                        await writer.drain()
                finally:
                    self.receiving -= 1
                    self._last_request = asyncio.get_running_loop().time()
        except (asyncio.IncompleteReadError, ConnectionError, ValueError, TimeoutError):
            pass
        finally:
            writer.close()

    def descriptor(self, link: int) -> socket.socket:
        if self._port is None:
            self._port = socket.socket(fileno=4)
            self._port.setblocking(False)
        marker, fds, flags, _ = socket.recv_fds(self._port, 32, 1, socket.MSG_CMSG_CLOEXEC if sys.platform == "linux" else 0)
        if marker != str(link).encode() or len(fds) != 1 or flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC):
            for fd in fds:
                os.close(fd)
            raise ValueError("Unmatched capability descriptor")
        sock = socket.socket(fileno=fds[0])
        sock.set_inheritable(False)
        sock.setblocking(False)
        return sock

    async def receive(self, body: bytes, attachment: int):
        grant = json.loads(body)
        if "demand" in grant:
            answer = self._requests.get(grant["demand"])
            if answer is not None and not answer.done():
                answer.set_result(grant["ready"] is True)
            return b""
        link = grant["id"]
        service = grant["service"]
        receiving = grant["provider"] == self.name
        local, remote = ("provider", "consumer") if receiving else ("consumer", "provider")
        if (grant[local] != self.name or grant[remote] == self.name or grant[local + "_generation"] != attachment
                or service not in (self.services if receiving else self.required)):
            raise PermissionError("Link outside service declaration")
        sock = self.descriptor(link)
        try:
            reader, writer = await asyncio.open_connection(sock=sock)
        except BaseException:
            sock.close()
            raise
        peer = grant[remote]
        if receiving:
            key = service, peer, grant["consumer_generation"]
            if old := self.servers.pop(key, None):
                old[0].close()
                await old[1]
            task = asyncio.create_task(self._serve(service, peer, link, reader, writer))
            self.servers[key] = writer, task

            def finished(done: asyncio.Task) -> None:
                if self.servers.get(key) == (writer, done):
                    self.servers.pop(key, None)

            task.add_done_callback(finished)
        else:
            if old_client := self.clients.pop((service, peer), None):
                old_client.writer.close()
            self.clients[service, peer] = Client(link, reader, writer)
        return b""

    async def close(self):
        self._writer = None
        if self._admission and not self._admission[1].done():
            self._admission[1].cancel()
        for answer in self._requests.values():
            if not answer.done():
                answer.set_result(False)
        if self._port:
            self._port.close()
        for client in self.clients.values():
            client.writer.close()
        for writer, task in self.servers.values():
            writer.close()
            task.cancel()
        await asyncio.gather(*(task for _, task in self.servers.values()), return_exceptions=True)
        self.servers.clear()
        self.clients.clear()
