"""Process-local physical channel owner, with one Portal ingress stream per mount."""
from __future__ import annotations

import asyncio
from collections import deque
import json
import logging
import os
from pathlib import Path
import socket

import _pal_sidecar as rpc
from pal.channel import native_installed_provider as provider
from pal.plugins.peers import Service, chunks
from pal.plugins.sidecar import Plugin, _encode


def _tuple(value):
    return tuple(map(_tuple, value)) if isinstance(value, list) else value


class _Stream:
    def __init__(self, ticket: str, link: int, reader: int, stream: socket.socket, echo: socket.socket):
        self.ticket = ticket
        self.link = link
        self.stream = stream
        self.echo = echo
        self.reader = reader
        self.loop = asyncio.get_running_loop()
        self.wake = asyncio.Event()
        self.failures: deque = deque()
        self.echo_fd = provider.channel_echo_fd(ticket)
        if self.echo_fd < -1:
            raise RuntimeError("unknown physical display target")
        self.loop.add_reader(reader, self._ready)
        if self.echo_fd >= 0:
            self.loop.add_reader(echo.fileno(), self._echo)
        self.task = self.loop.create_task(self._pump())

    def _ready(self):
        try:
            if not os.read(self.reader, 65536):
                self.stream.close()
                self.loop.remove_reader(self.reader)
        except BlockingIOError:
            return
        self.wake.set()

    def _echo(self):
        # Delivery is best effort. Never wait for the display backlog.
        try:
            frame = self.echo.recv(32769)
            if len(frame) > 32768 or os.write(self.echo_fd, frame) != len(frame):
                raise OSError("echo datagram not accepted")
        except OSError as error:
            logging.warning("Physical display rejected echo (%s)", type(error).__name__)

    async def _pump(self):
        serial = 0
        try:
            while True:
                await self.wake.wait()
                self.wake.clear()
                while True:
                    item = self.failures.popleft() if self.failures else provider.pull_event(self.ticket)
                    if item is None:
                        break
                    serial += 1
                    for part in chunks(_encode(item), limit=32 * 1024 * 1024):
                        await self.loop.sock_sendall(self.stream, rpc.peer_request(self.link, serial, part))
        except Exception as error:
            logging.error("Physical ingress failed (%s)", type(error).__name__)
            self.stream.close()

    def deliver(self, op, data):
        if op == "ingress_ack":
            if len(data) != 2 or not isinstance(data[0], str) or type(data[1]) is not int:
                return None
            return b"0" if provider.accept_selection(self.ticket, *data) else None
        if op == "remember":
            return b"0" if provider.route_snapshot(self.ticket, data) is not None else None
        submit = {"present": provider.submit, "task": provider.submit_task_notice,
                  "sleep": provider.submit_sleep_notice, "cache": provider.submit_cache_notice}[op]
        if submit(self.ticket, data) != 0:
            if len(self.failures) >= 128:
                self.stream.close()
                return None
            self.failures.append({"receipt": (data[0], 1, 0)})
            self.wake.set()
        return b"0"

    async def close(self):
        self.loop.remove_reader(self.reader)
        if self.echo_fd >= 0:
            self.loop.remove_reader(self.echo.fileno())
        self.task.cancel()
        try:
            await self.task
        except asyncio.CancelledError:
            pass
        self.stream.close()
        self.echo.close()


class Channel(Plugin):
    def __init__(self, name: str, package: Path):
        super().__init__(name)
        self.package = package
        self.streams: dict[str, _Stream] = {}

    def describe(self):
        return _encode({**json.loads(super().describe()), "continuous": True, "observations": True})

    def idle(self):
        return not self.streams

    def _open(self, row):
        ticket, link = row["ticket"], row["link"]
        stream = self.peers.descriptor(link)
        echo = None
        try:
            echo = self.peers.descriptor(link)
            receipt = provider.open_channel_generation(
                os.environ["PAL_PLUGIN_STATE"], row["endpoint"], row["kind"], self.name, row["version"],
                ticket, _tuple(row["menu"]), row["generation"], package_root=self.package,
                endpoint_record=tuple(row["record"]), peer_call=self.peers.call, bindings=_tuple(row["bindings"]),
                selection_ack=row.get("selection_ack") is True,
            )
            reader, *flags = (receipt,) if isinstance(receipt, int) else receipt
            if reader < 0:
                return None
            mount = _Stream(ticket, link, reader, stream, echo)
            self.streams[ticket] = mount
            return _encode({"flags": flags, "echo": mount.echo_fd >= 0,
                            "selection_ack": provider.accepts_selection_ack(ticket),
                            "activity": provider.channel_tool_activity(ticket) == 1,
                            "current_turn_final_only": provider.current_turn_final_only(ticket),
                            "auth": provider.channel_auth_fields(ticket)})
        finally:
            if ticket not in self.streams:
                stream.close()
                if echo is not None:
                    echo.close()

    async def _decide(self, row):
        import time
        from pal.execution.native_approval import Card, Decision, pin

        ticket = row["ticket"]
        stream = self.streams.get(ticket)
        route = tuple(row["route"])
        root = os.environ["PAL_PLUGIN_STATE"]
        owner = pin(root, route)
        if owner is None or stream is None or owner.loop.is_closed():
            return None
        card = Card(row["identity"], route[3], route[2], row["text"], row["expires"])
        remaining = None if card.expires_at is None else card.expires_at - time.time()
        if remaining is not None and remaining <= 0:
            decision = Decision.EXPIRED
        else:
            answer = asyncio.run_coroutine_threadsafe(owner.present(card), owner.loop)
            try:
                decision = await asyncio.wait_for(asyncio.wrap_future(answer), remaining)
            except TimeoutError:
                decision = Decision.EXPIRED
            if pin(root, route) is not owner or self.streams.get(ticket) is not stream:
                decision = Decision.CANCELLED
        if not isinstance(decision, Decision):
            return None
        return _encode([card.identity, decision.value])

    async def operate(self, method: int, body: bytes) -> bytes | None:
        if method == rpc.Decision:
            return await self._decide(json.loads(body))
        if method not in (rpc.Configure, rpc.Deliver, rpc.Menu):
            return await super().operate(method, body)
        row = json.loads(body)
        if method == rpc.Menu:
            return str(provider.refresh_channel_menu(row["generation"], _tuple(row["menu"]))).encode()
        op = row["op"]
        if method == rpc.Deliver:
            return self.streams[row["ticket"]].deliver(op, _tuple(row["data"]))
        if op == "release":
            return str(provider.release_channel_generation(row["generation"])).encode()
        ticket = row["ticket"]
        if op == "open" and ticket not in self.streams:
            return self._open(row)
        if op == "fence":
            return str(provider.fence_channel_queue(ticket, int(row["pause"]))).encode()
        if op == "close":
            if mount := self.streams.pop(ticket, None):
                await mount.close()
            return str(provider.close_queue(ticket)).encode()
        return None

    async def close(self):
        for ticket, mount in self.streams.items():
            await mount.close()
            if provider.close_queue(ticket):
                logging.error("Physical mount did not close cleanly")


def run(name: str, source: str, *, consumes: tuple[str, ...] = (), services: dict[str, Service] | None = None) -> None:
    channel = Channel(name, Path(source).resolve(strict=True).parent)
    channel.peers.required.update(consumes)
    channel.peers.services.update(services or {})
    channel.run()
