"""Observe queued shared leases in the selected backend without changing admission."""
from __future__ import annotations

import asyncio
import threading

from pal.foundation.native_lifecycle_gate import NativeLifecycleGate


def observe_queued_readers(gate, monkeypatch):
    if isinstance(gate, NativeLifecycleGate):
        async def wait(count: int) -> None:
            async with asyncio.timeout(2):
                while gate.snapshot().waiting_readers < count:
                    await asyncio.sleep(0.001)
        return wait

    original = gate._acquire_read
    entered = threading.Condition()
    count = 0

    def acquire():
        nonlocal count
        with entered:
            count += 1
            entered.notify_all()
        original()

    monkeypatch.setattr(gate, "_acquire_read", acquire)

    def await_count(target):
        with entered:
            return entered.wait_for(lambda: count >= target, 2)

    async def wait(target: int) -> None:
        assert await asyncio.to_thread(await_count, target)

    return wait
