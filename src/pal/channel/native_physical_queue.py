"""Detached human input and presentation at the optional Native channel edge.

No core context, model, execution or control owner is constructed here. A
provider's own lane normalizes input and renders presentation. The Native
lane only dequeues/queues bounded values through the Portal contract.
"""
from __future__ import annotations

from collections import deque
from collections.abc import Callable
import json
import logging
import os

from pal.shared.agent_io import ChannelEnvelope, ResponseHandle
from pal.shared.enums import EventKind, SourceKind


NativeBody = str | tuple[tuple[str, str], ...]
NativeInput = tuple[str, str, str, NativeBody]
NativeFrame = tuple[str, ...]
NativePresentation = tuple[int, str, str, tuple[NativeFrame, ...], int, str]
NativeReceipt = tuple[int, int, int]


class NativePhysicalQueue:
    """One physical endpoint's queues; the provider lane owns render effects.

    Python callers operate with the GIL. Notifications are hints, not delivery
    receipts. A presentation is admitted before the provider calls render;
    only successful render publishes a successful receipt.
    """

    CAPACITY = 64

    def __init__(self, endpoint_id: str, notify_output: Callable[[], None]) -> None:
        self.endpoint_id = endpoint_id
        self._notify_output = notify_output
        self._input: deque[NativeInput] = deque()
        self._output: deque[NativePresentation] = deque()
        self._receipts: deque[NativeReceipt] = deque()
        self._routes: dict[str, tuple[ResponseHandle, str]] = {}
        self._inflight = 0
        self._closed = False
        self._read, self._write = os.pipe()
        try:
            os.set_blocking(self._read, False)
            os.set_blocking(self._write, False)
        except BaseException:
            os.close(self._read)
            os.close(self._write)
            raise

    @property
    def wake_fd(self) -> int:
        return self._read

    def _wake(self) -> None:
        try:
            os.write(self._write, b"\x01")
        except BlockingIOError:
            # A saturated pipe already has a pending notification.
            pass

    def offer(self, envelope: ChannelEnvelope, actor: str, body: NativeBody) -> bool:
        """Accept only human ingress and an already normalized semantic body."""
        event = envelope.event
        request = event.correlation_id or event.event_id
        if (
            self._closed
            or envelope.endpoint.endpoint_id != self.endpoint_id
            or envelope.response_handle.endpoint_id != self.endpoint_id
            or event.source_kind != SourceKind.CHANNEL
            or event.event_kind != EventKind.USER_MESSAGE
            or envelope.slash_input is not None
            or not actor
            or not request
            or request in self._routes
            or len(self._routes) >= self.CAPACITY
        ):
            return False
        target = json.dumps(envelope.response_handle.reply_target, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
        self._routes[request] = (envelope.response_handle, target)
        self._input.append((actor, request, target, body))
        self._wake()
        return True

    def take_input(self) -> NativeInput | None:
        return self._input.popleft() if self._input else None

    def submit(self, presentation: NativePresentation) -> int:
        _, request, target, _, _, _ = presentation
        route = self._routes.get(request)
        if self._closed or route is None or route[1] != target:
            return -1
        if len(self._output) + self._inflight + len(self._receipts) >= self.CAPACITY:
            return 1
        self._output.append(presentation)
        # Wake the real provider's own lane, not a native turn callback.
        self._notify_output()
        return 0

    def take_receipt(self) -> NativeReceipt | None:
        return self._receipts.popleft() if self._receipts else None

    def render_one(self, render: Callable[[ResponseHandle, tuple[NativeFrame, ...], str], None]) -> bool:
        """Run at most one physical presentation on the provider's lane."""
        if self._closed or not self._output:
            return False
        ticket, request, _, frames, extent, kind = self._output.popleft()
        self._inflight += 1
        try:
            render(self._routes[request][0], frames, kind)
        except Exception as error:
            # A failed effect is not an accepted delivery. Keep the diagnostic
            # type local to the provider; do not send raw exception text to the model.
            logging.getLogger(__name__).error("Physical presentation failed: %s", type(error).__name__)
            receipt = (ticket, 1, 0)
        else:
            receipt = (ticket, 0, extent)
        finally:
            if kind == "terminal":
                self._routes.pop(request, None)
        self._receipts.append(receipt)
        self._inflight -= 1
        self._wake()
        return True

    def close(self) -> bool:
        if self._closed or self._inflight:
            return False
        self._closed = True
        clean = not self._output and not self._receipts and not self._inflight
        self._input.clear()
        self._routes.clear()
        os.close(self._read)
        os.close(self._write)
        return clean
