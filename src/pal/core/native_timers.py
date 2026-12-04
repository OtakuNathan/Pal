"""Native one-shot deadline adapter for module-owned Python callbacks.

No Python clock, deadline heap or periodic scan. The FF resident owns timer
admission, expiry order and cancellation receipts. This owner retains callbacks
and checks the module generation just before starting a due callback.
"""
from __future__ import annotations

import asyncio
from collections import deque
from collections.abc import Callable
from concurrent.futures import Future
from dataclasses import dataclass, field
import math
from threading import RLock, get_ident
from typing import Protocol, TypeVar

_T = TypeVar("_T")

from pal.foundation.diagnostics import exception_report
from pal.shared.timers import TimerCallback


class NativeTimerTransport(Protocol):
    def schedule_timer(self, reference: str, delay_ms: str) -> str: ...
    def cancel_timer(self, reference: str) -> bool: ...
    def ack_timer(self, reference: str) -> bool: ...


@dataclass(eq=False)
class NativeTimerHandle:
    scope: NativeTimerScope
    reference: str
    callback: TimerCallback | None
    _pending: bool = True
    _delivered: bool = False

    @property
    def pending(self) -> bool:
        with self.scope.scheduler.lock:
            return self._pending and not self.scope.closed and not self.scope.scheduler.closed

    def cancel(self) -> None:
        self.scope.scheduler._on_owner(self._cancel_owner)

    def _cancel_owner(self) -> None:
        with self.scope.scheduler.lock:
            self.scope.scheduler._withdraw(self)


@dataclass(eq=False)
class NativeTimerScope:
    scheduler: NativeTimerScheduler
    closed: bool = False
    handles: set[NativeTimerHandle] = field(default_factory=set)
    owner_is_current: Callable[[], bool] | None = field(default=None, init=False, repr=False)

    def bind_owner(self, is_current: Callable[[], bool]) -> None:
        with self.scheduler.lock:
            if self.closed or self.scheduler.closed:
                raise RuntimeError("timer owner is closed")
            if self.owner_is_current is not None:
                raise ValueError("timer scope already has an owner")
            self.owner_is_current = is_current

    def schedule(self, delay_seconds: float, callback: TimerCallback) -> NativeTimerHandle:
        return self.scheduler._schedule(self, delay_seconds, callback)

    def close(self) -> None:
        self.scheduler._on_owner(self._close_owner)

    def _close_owner(self) -> None:
        with self.scheduler.lock:
            if self.closed:
                return
            self.closed = True
            for handle in tuple(self.handles):
                self.scheduler._withdraw(handle)
            self.scheduler.scopes.discard(self)


class NativeTimerScheduler:
    """Business callback registry and ordered receipt consumer, not a timer heap."""

    def __init__(self, transport: NativeTimerTransport, loop: asyncio.AbstractEventLoop,
                 record_diagnostic: Callable[[str, dict[str, str]], None] | None = None, *,
                 native_dispatch: bool = False) -> None:
        self.transport = transport
        self.loop = loop
        self._owner_thread = get_ident()
        self.record_diagnostic = record_diagnostic
        self.native_dispatch = native_dispatch
        self.lock = RLock()
        self.closed = False
        self.scopes: set[NativeTimerScope] = set()
        self._serial = 0
        self._receipts: dict[str, NativeTimerHandle] = {}
        self._native_due: dict[str, NativeTimerHandle] = {}
        # Native already made every expiry decision. This FIFO only serializes
        # owner-side callback effects, preserving the legacy callback contract.
        self._ready: deque[NativeTimerHandle] = deque()
        self._runner: asyncio.Task[None] | None = None

    def _on_owner(self, operation: Callable[[], _T]) -> _T:
        if get_ident() == self._owner_thread:
            return operation()
        # The synchronous plugin timer facade may be entered by a worker.
        # Marshal before taking its registry lock; the business owner never
        # waits on a worker holding that lock.
        if not self.loop.is_running() or self.loop.is_closed():
            raise RuntimeError("native timer business owner is unavailable")
        receipt: Future[_T] = Future()

        def deliver() -> None:
            try:
                receipt.set_result(operation())
            except BaseException as error:
                receipt.set_exception(error)

        self.loop.call_soon_threadsafe(deliver)
        return receipt.result()

    def open_scope(self) -> NativeTimerScope:
        with self.lock:
            if self.closed:
                raise RuntimeError("timer scheduler is closed")
            scope = NativeTimerScope(self)
            self.scopes.add(scope)
            return scope

    def _schedule(self, scope: NativeTimerScope, delay_seconds: float,
                  callback: TimerCallback) -> NativeTimerHandle:
        return self._on_owner(lambda: self._schedule_owner(scope, delay_seconds, callback))

    def _schedule_owner(self, scope: NativeTimerScope, delay_seconds: float,
                        callback: TimerCallback) -> NativeTimerHandle:
        delay = float(delay_seconds)
        if not math.isfinite(delay):
            raise ValueError("timer delay must be finite")
        # Native deadlines use monotonic nanoseconds with uint64 identities.
        milliseconds = max(0.0, delay) * 1000
        if not math.isfinite(milliseconds) or milliseconds >= (1 << 64):
            raise ValueError("timer delay exceeds native clock range")
        with self.lock:
            if scope.closed or self.closed:
                raise RuntimeError("timer owner is closed")
            self._serial += 1
            if self._serial >= 1 << 64:
                raise RuntimeError("timer identities exhausted")
            reference = str(self._serial)
            handle = NativeTimerHandle(scope, reference, callback)
            self._receipts[reference] = handle
            scope.handles.add(handle)
            try:
                result = self.transport.schedule_timer(reference, str(math.ceil(milliseconds)))
            except BaseException:
                self._receipts.pop(reference)
                self._discard(handle)
                raise
            if result != "queued":
                self._receipts.pop(reference)
                self._discard(handle)
                if result == "invalid":
                    raise ValueError("native deadline rejected the timer identity or delay")
                raise RuntimeError(f"native deadline admission {result}")
            return handle

    def _discard(self, handle: NativeTimerHandle) -> None:
        handle._pending = False
        handle.callback = None
        handle.scope.handles.discard(handle)

    def _withdraw(self, handle: NativeTimerHandle) -> None:
        if not handle._pending:
            return
        self._discard(handle)
        if handle.reference in self._receipts:
            # A false result means native already emitted its terminal. The
            # owner guard still prevents a not-yet-started due callback.
            self.transport.cancel_timer(handle.reference)
        elif handle._delivered:
            if self.native_dispatch:
                self.transport.cancel_timer(handle.reference)
            else:
                self._ready.remove(handle)
                self._ack(handle)

    def _ack(self, handle: NativeTimerHandle) -> None:
        if not self.transport.ack_timer(handle.reference):
            raise RuntimeError("native timer rejected its exposed receipt acknowledgement")
        handle._delivered = False

    def receive(self, reference: str, status: str) -> None:
        with self.lock:
            if status not in {"due", "cancelled", "shutdown", "unavailable"}:
                raise RuntimeError(f"unknown native timer disposition {status!r}")
            handle = self._receipts.pop(reference)
            handle._delivered = True
            if status == "due" and self.native_dispatch:
                # The native lane still owns callback admission. Keep the
                # receipt until dispatch or explicit discard, even if the
                # module generation already withdrew the callable.
                self._native_due[reference] = handle
            elif status == "due" and handle.pending:
                self._ready.append(handle)
                if self._runner is None:
                    self._runner = self.loop.create_task(self._consume(), name="native.timer.callbacks")
            else:
                self._discard(handle)
                self._ack(handle)
                if status == "unavailable":
                    self._diagnostic(reference, "native timer could not be armed")

    async def _consume(self) -> None:
        while True:
            with self.lock:
                if not self._ready:
                    self._runner = None
                    return
                handle = self._ready.popleft()
                if not handle.pending:
                    self._discard(handle)
                    self._ack(handle)
                    continue
                callback = self._consume_handle(handle)
            await self._invoke(handle, callback)

    def _consume_handle(self, handle: NativeTimerHandle) -> TimerCallback | None:
        callback = handle.callback if handle.pending else None
        self._discard(handle)
        self._ack(handle)
        return callback

    async def _invoke(self, handle: NativeTimerHandle, callback: TimerCallback | None) -> None:
        try:
            if (callback is not None and not handle.scope.closed
                    and (handle.scope.owner_is_current is None or handle.scope.owner_is_current())):
                await callback()
        except (Exception, asyncio.CancelledError) as error:
            self._diagnostic(handle.reference, exception_report(error))

    async def run_native_callback(self, reference: str) -> None:
        with self.lock:
            handle = self._native_due.pop(reference)
            callback = self._consume_handle(handle)
        await self._invoke(handle, callback)

    def discard_native_callback(self, reference: str) -> None:
        with self.lock:
            handle = self._native_due.pop(reference, None)
            if handle is not None:
                self._consume_handle(handle)

    def _diagnostic(self, reference: str, error: str) -> None:
        payload = {"event_id": reference, "error": error}
        try:
            if self.record_diagnostic is not None:
                self.record_diagnostic("runtime.timer.failed", payload)
            else:
                self.loop.call_exception_handler({"message": "runtime.timer.failed", **payload})
        except Exception as failure:
            self.loop.call_exception_handler({"message": "native timer diagnostic handler failed", "exception": failure})

    def close(self) -> None:
        self._on_owner(self._close_owner)

    def _close_owner(self) -> None:
        with self.lock:
            if self.closed:
                return
            self.closed = True
            for scope in tuple(self.scopes):
                scope.close()

    @property
    def pending_receipts(self) -> int:
        with self.lock:
            return len(self._receipts) + len(self._native_due)

    def is_callback_task(self) -> bool:
        return asyncio.current_task() is self._runner

    async def join(self) -> None:
        # The bridge calls this after native's stopped receipt. All pending
        # deadlines were cancelled; an already-started owner callback may join.
        if self.pending_receipts:
            raise RuntimeError("native timer receipts did not settle before join")
        runner = self._runner
        if runner is not None:
            await asyncio.shield(runner)
