"""Wake-only link and acknowledged task transfers for one provider instance."""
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
    marker = b"1"
    started = None

    def __init__(self, tasks=None):
        self.tasks = tasks
        self.port = tasks or ToolObservations(validate=_check_observation)
        self.wake = None
        self.loop = None
        self.reader = tasks.descriptor if tasks else self.port.reader.fileno()
        self.released: deque[int] = deque()
        self.fragments: bytes = b""

    def connect(self, descriptor):
        if self.wake is not None:
            descriptor.close()
            raise ValueError("Event link already mounted")
        self.wake = descriptor
        self.loop = asyncio.get_running_loop()
        if self.started:
            self.started()
        self._arm()

    def _arm(self):
        self.loop.add_reader(self.reader, self._notify)

    def _notify(self):
        self.loop.remove_reader(self.reader)
        try:
            self.wake.send(self.marker)
        except BlockingIOError:
            # A full socket already carries a wakeup.
            pass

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
        if op == "next":
            if not self.fragments:
                raise ValueError("Stale event fragment")
        else:
            if self.fragments:
                raise ValueError("Previous event not consumed")
            if op == "take":
                if self.tasks and self.tasks.poll and type(request.get("background")) is bool:
                    result = self.tasks.poll(request["background"])
                else:
                    result = self.port.take()
            elif op == "settle":
                result = self.port.settle(request["claim"], request["disposition"])
            elif op == "select" and self.tasks and self.tasks.select:
                result = self.tasks.select(tuple(request["selection"]))
            else:
                raise ValueError("Unsupported event operation")
            if type(result) is int and op != "select":
                self._arm()
            self.fragments = _encode_event(result)
        part, self.fragments = self.fragments[:524288], self.fragments[524288:]
        return (b"\x00" if self.fragments else b"\x01") + part

    def close(self):
        if self.wake is not None:
            self.loop.remove_reader(self.reader)
            self.wake.close()
        if self.tasks is None:
            self.port.close()
