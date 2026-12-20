"""Relay only approved Skill content and role-authorized Web Search requests."""
from __future__ import annotations

import asyncio
import json
import os
import socket
import sys

from pal.bunshin.role_reads import READ_PACKET_BYTES, IncompleteRoleRequest, receive_role_request
from pal.foundation.sidecar import pack_sidecar_message

SERVICES = {"inject_skill": "skill.inject.v1", "search_web": "web.search.v1", "role_view": "skill.role_view.v1"}


class ManagerReads:
    def __init__(self, channel: socket.socket, peers):
        self.channel = channel
        self.peers = peers
        self.pending: set[asyncio.Task] = set()

    def start(self, authorized):
        self.authorized = frozenset(authorized)
        self.channel.setblocking(False)
        asyncio.get_running_loop().add_reader(self.channel.fileno(), self._accept)

    async def close(self):
        if self.channel.fileno() < 0:
            return
        asyncio.get_running_loop().remove_reader(self.channel.fileno())
        self.channel.close()
        for task in self.pending:
            task.cancel()
        await asyncio.gather(*self.pending, return_exceptions=True)

    def _accept(self):
        try:
            packet, fds, flags, _ = socket.recv_fds(self.channel, READ_PACKET_BYTES, 1)
        except BlockingIOError:
            return
        if (len(fds) != 1 or flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC)
                or len(self.pending) >= 16):
            for fd in fds:
                os.close(fd)
            print("Bunshin read admission refused", file=sys.stderr)
            return
        client = socket.socket(fileno=fds[0])
        client.set_inheritable(False)
        client.setblocking(False)
        task = asyncio.create_task(self._serve(client, packet))
        self.pending.add(task)

        def release(completed):
            # A task can be cancelled before the coroutine starts.
            client.close()
            self.pending.discard(completed)

        task.add_done_callback(release)

    async def _serve(self, client: socket.socket, packet: bytes):
        loop = asyncio.get_running_loop()
        deadline = loop.time() + 55
        try:
            async with asyncio.timeout_at(deadline):
                request = await receive_role_request(client, packet)
                service = SERVICES[request["operation"]]
                if set(request) != {"operation", "arguments"} or type(request["arguments"]) is not dict:
                    raise ValueError("invalid role request")
                data = json.dumps(request["arguments"], allow_nan=False, ensure_ascii=False).encode()
                if len(data) > 65536:
                    raise ValueError("oversized role request")
                if service == SERVICES["role_view"] and service not in self.authorized:
                    # An ungranted optional catalogue contributes no additional
                    # rows. An explicitly granted but failed read is an error.
                    value = {"granted": False}
                else:
                    value = json.loads(await self.peers.call(service, data))
                if type(value) is not dict:
                    raise ValueError("invalid peer response")
                reply = pack_sidecar_message({"ok": True, "result": value})
        except IncompleteRoleRequest as error:
            print(error, file=sys.stderr)
            reply = pack_sidecar_message({"ok": False, "error": "incomplete_request"})
        except Exception as error:
            print(f"Bunshin provider read failed ({type(error).__name__})", file=sys.stderr)
            reply = pack_sidecar_message({"ok": False})
        try:
            async with asyncio.timeout_at(deadline + 4):
                await loop.sock_sendall(client, reply)
        except OSError as error:
            print(f"Bunshin read reply failed ({type(error).__name__})", file=sys.stderr)
