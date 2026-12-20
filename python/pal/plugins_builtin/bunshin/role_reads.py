"""Relay only approved Skill content and role-authorized Web Search requests."""
from __future__ import annotations

import asyncio
import json
import socket
import sys

from pal.bunshin.role_reads import MAX_PENDING_READS
from pal.foundation.sidecar import pack_sidecar_message, read_sidecar_message

SERVICES = {"inject_skill": "skill.inject.v1", "search_web": "web.search.v1", "role_view": "skill.role_view.v1"}


class ManagerReads:
    def __init__(self, channel: socket.socket, peers):
        self.channel = channel
        self.peers = peers
        self.pending: set[asyncio.Task] = set()
        self._writer: asyncio.StreamWriter | None = None
        self._receiver: asyncio.Task | None = None

    async def start(self, authorized):
        self.authorized = frozenset(authorized)
        if self._receiver is not None:
            if self._receiver.done():
                raise ConnectionError("Bunshin read channel closed")
            return
        reader, self._writer = await asyncio.open_connection(sock=self.channel)
        self._receiver = asyncio.create_task(self._receive(reader, self._writer), name="bunshin-read-requests")

    async def close(self):
        if self._receiver is None:
            self.channel.close()
            return
        self._receiver.cancel()
        if self._writer is not None:
            self._writer.transport.abort()
        await asyncio.gather(self._receiver, return_exceptions=True)

    async def _receive(self, reader, writer):
        last = 0
        try:
            while True:
                # Keep reading for EOF even with every provider slot occupied.
                # A departing Manager must release those slots immediately.
                request = await read_sidecar_message(reader)
                serial = request.get("id")
                if type(serial) is not int or serial != last + 1:
                    raise ValueError("invalid Bunshin read sequence")
                if len(self.pending) >= MAX_PENDING_READS:
                    await asyncio.wait(self.pending, return_when=asyncio.FIRST_COMPLETED)
                last = serial
                task = asyncio.create_task(self._serve(writer, serial, request))
                self.pending.add(task)
                task.add_done_callback(self.pending.discard)
        except asyncio.IncompleteReadError as error:
            if error.partial or error.expected != 4 or self.pending:
                print(f"Bunshin read stream ended ({len(error.partial)}/{error.expected} bytes)", file=sys.stderr)
        except Exception as error:
            print(f"Bunshin read stream failed ({type(error).__name__})", file=sys.stderr)
        finally:
            writer.transport.abort()
            for task in self.pending:
                task.cancel()
            await asyncio.gather(*self.pending, return_exceptions=True)

    async def _serve(self, writer, serial, request):
        try:
            async with asyncio.timeout(55):
                if set(request) != {"id", "operation", "arguments"} or type(request["arguments"]) is not dict:
                    raise ValueError("invalid role request")
                service = SERVICES[request["operation"]]
                data = json.dumps(request["arguments"], allow_nan=False, ensure_ascii=False).encode()
                if len(data) > 65536:
                    raise ValueError("oversized role request")
                if service == SERVICES["role_view"] and service not in self.authorized:
                    # An optional catalogue without a grant contributes no rows.
                    value = {"granted": False}
                else:
                    value = json.loads(await self.peers.call(service, data))
                if type(value) is not dict:
                    raise ValueError("invalid peer response")
                reply = pack_sidecar_message({"id": serial, "ok": True, "result": value})
        except Exception as error:
            print(f"Bunshin provider read failed ({type(error).__name__})", file=sys.stderr)
            reply = pack_sidecar_message({"id": serial, "ok": False})
        try:
            # Providers finish independently. Each write enqueues one frame
            # before drain can yield to another completion on this loop.
            writer.write(reply)
            async with asyncio.timeout(5):
                await writer.drain()
        except (OSError, RuntimeError) as error:
            print(f"Bunshin read reply failed ({type(error).__name__})", file=sys.stderr)
            writer.transport.abort()
