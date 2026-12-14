"""Join a synchronous decorated capability before releasing its owner."""
from __future__ import annotations

import asyncio
import inspect
import logging
import threading
from concurrent.futures import ThreadPoolExecutor
from typing import Any

from pal.execution.contracts import CapabilityCall
from pal.shared import BoundCapabilityAction
from pal.shared.diagnostics import exception_report


async def run_bound_worker(
    executor: ThreadPoolExecutor | None, binding: BoundCapabilityAction,
    call: CapabilityCall, logger: logging.Logger,
) -> Any:
    cancelled = threading.Event()

    def invoke() -> Any:
        # Cancellation must still prevent a queued call from starting.
        if not cancelled.is_set():
            return binding.callable(call)
        return None

    worker = asyncio.get_running_loop().run_in_executor(executor, invoke)
    try:
        return await asyncio.shield(worker)
    except asyncio.CancelledError:
        cancelled.set()
        # Cancelling the waiter cannot stop an already-running thread.
        # Drain it under the outer lifecycle fence, including subsequent
        # cancellation requests, then propagate the original cancellation.
        while not worker.done():
            try:
                await asyncio.shield(worker)
            except asyncio.CancelledError:
                continue
            except BaseException:
                break
        if not worker.cancelled():
            try:
                result = worker.result()
            except BaseException as exc:
                logger.warning(
                    "Synchronous capability %s failed while cancellation was pending:\n%s",
                    call.name, exception_report(exc),
                )
            else:
                if inspect.iscoroutine(result):
                    result.close()
        raise
