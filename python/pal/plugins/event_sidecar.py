"""Device-owned event pump. Only the local producer uses a readiness descriptor."""
from __future__ import annotations

import asyncio
import json
from collections import deque
import weakref

from pal.execution.tool_observations import Packet, ToolObservations

_MAX_EVENT_BYTES = 32 * 1024 * 1024


def _encode_event(result: object) -> bytes:
    encoded = json.dumps(result, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode()
    if len(encoded) > _MAX_EVENT_BYTES:
        raise ValueError("Event exceeds transfer budget")
    return encoded


def _check_observation(packet: Packet, size: int) -> None:
    # Up to six bytes per input byte for JSON escapes. The two claim IDs,
    # fixed ticket route and at most 64 uint64 budgets fit in 4 KiB.
    if size * 6 + 4096 > _MAX_EVENT_BYTES:
        _encode_event(packet)


class EventPort:
    started = None

    def __init__(self, tasks=None):
        self.tasks = tasks
        self.port = tasks or ToolObservations(validate=_check_observation)
        self.wake = None
        self.loop = None
        self.reader = tasks.descriptor if tasks else self.port.reader.fileno()
        self.released: deque[int] = deque()
        self.pending = None
        self.pump = None
        self.settled = None

    def connect(self, peers):
        if self.wake is not None:
            raise ValueError("Event link already mounted")
        self.wake = peers
        self.loop = asyncio.get_running_loop()
        if self.started:
            self.started()
        self._arm()

    def _arm(self):
        self.loop.add_reader(self.reader, self._notify)

    def _notify(self):
        if self.wake is None or self.pump is not None:
            return
        self.loop.remove_reader(self.reader)
        self.pump = self.loop.create_task(self._publish())
        self.pump.add_done_callback(self._finished)

    def _finished(self, task):
        if task.cancelled():
            return
        if error := task.exception():
            # A lost admission or settlement is uncertain. Retire this
            # connection instead of replaying a potentially delivered event.
            self.loop.call_exception_handler({"message": "Device event transfer failed", "exception": error})
            if self.wake is not None:
                self.wake.disconnect()
            return
        if self.wake is not None:
            self.pump = None
            self._arm()

    async def _publish(self):
        packet = None
        while self.wake is not None:
            if packet is None:
                packet = self.tasks.poll(True) if self.tasks and self.tasks.poll else self.port.take()
            if type(packet) is int:
                if packet in (0, 4):
                    return
                if packet not in (1, 2):
                    raise RuntimeError("Device event source failed")
                await asyncio.sleep(0.2 if packet == 2 else 0)
                packet = None
                continue
            self.pending = packet[0]
            self.settled = self.loop.create_future()
            trace = self.tasks.receipt if self.tasks else None
            payload = _encode_event((*packet, trace()) if trace else packet)
            if not await self.wake.post_event(payload):
                # Admission was explicitly refused. No terminal ACK was issued.
                packet = self.port.settle(self.pending, 2)
            else:
                packet = await self.settled
            self.pending = self.settled = None

        # An accepted part can yield the next private claim synchronously.
        # It never crossed Portal and must be handed back as unsubmitted.
        if packet is not None and type(packet) is not int:
            packet = self.port.settle(packet[0], 2)
        if packet is not None and (type(packet) is not int or packet not in (0, 1, 2, 4)):
            raise RuntimeError("Device event withdrawal failed")

    async def withdraw(self, request):
        if self.wake is None:
            raise ValueError("No event outlet")
        if "claim" in request:
            if request.get("disposition") not in (2, 3):
                raise ValueError("Withdrawal cannot acknowledge delivery")
            self.dispatch(dict(request, op="settle"))
        elif "disposition" in request:
            raise ValueError("Missing withdrawal claim")
        self.loop.remove_reader(self.reader)
        self.wake = None
        if self.pump is not None:
            # A crossing offer still needs its own admission response.
            async with asyncio.timeout(2):
                await asyncio.shield(self.pump)
            self.pump = None

    def idle(self):
        return self.pump is None

    def offer(self, origin: int):
        if self.tasks is not None or self.wake is None:
            raise ValueError("No tool observation link")
        # The handler gets one closure and never sees private route metadata.
        callback = self.port.bind((str(origin), "ticket", "ticket", "ticket"))
        weakref.finalize(callback, self.released.append, origin)
        # The coroutine retains the callback until settlement, even if the
        # plugin discards its last handle immediately after starting an offer.
        async def submit(text):
            return await callback(text)
        return submit

    def drop(self) -> list[int]:
        released = list(self.released)
        self.released.clear()
        return released

    def dispatch(self, request: dict) -> bytes:
        if self.wake is None:
            raise ValueError("No event outlet")
        op = request["op"]
        if op == "select" and self.tasks and self.tasks.select:
            return _encode_event(self.tasks.select(tuple(request["selection"])))
        if (op != "settle" or self.settled is None or self.settled.done()
                or request["claim"] != self.pending or type(request["disposition"]) is not int
                or request["disposition"] not in (1, 2, 3)):
            raise ValueError("Invalid device event settlement")
        following = self.port.settle(self.pending, request["disposition"])
        self.settled.set_result(following)
        return _encode_event(3 if following == 3 else 1)

    def close(self):
        if self.wake is not None:
            self.loop.remove_reader(self.reader)
            self.wake = None
        if self.pump is not None:
            self.pump.cancel()
        if self.tasks is None:
            self.port.close()
