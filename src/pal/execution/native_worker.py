"""Compatibility worker effect and its FF-owned terminal receipt.

The native owner serializes claim, cancellation and settlement. The actual
concurrent Future, not a cancelled asyncio waiter, proves callback exit.
"""
from __future__ import annotations

import asyncio
from concurrent.futures import Future, ThreadPoolExecutor
from dataclasses import dataclass
import inspect
import logging
from typing import Any, Callable

from pal.foundation.native_lifecycle_gate import GateCode, NativeGateError, NativeLifecycleGate, WorkerObservation
from pal.shared.diagnostics import exception_report


@dataclass(frozen=True, slots=True)
class _Returned:
    observation: WorkerObservation
    value: Any = None


class _ClaimFailure(RuntimeError):
    pass


def _observe(worker: Future[_Returned]) -> tuple[WorkerObservation, Any, BaseException | None]:
    if not worker.done():
        raise RuntimeError("native worker settlement requires actual executor completion")
    if worker.cancelled():
        return WorkerObservation.EXECUTOR_CANCELLED, None, None
    try:
        returned = worker.result()
    except _ClaimFailure as error:
        return WorkerObservation.CLAIM_FAILED, None, error
    except BaseException as error:
        return WorkerObservation.RAISED, None, error
    return returned.observation, returned.value, None


async def run_native_worker(
    owner: NativeLifecycleGate,
    executor: ThreadPoolExecutor | None,
    function: Callable[[], Any],
    *,
    name: str,
    logger: logging.Logger,
) -> Any:
    if executor is None:
        raise NativeGateError("worker executor", GateCode.UNAVAILABLE)
    loop = asyncio.get_running_loop()
    notification: asyncio.Future[None] = loop.create_future()
    ticket = owner.prepare_worker()

    def invoke() -> _Returned:
        try:
            claimed = ticket.claim()
        except BaseException as failure:
            raise _ClaimFailure("native worker claim failed before handler entry") from failure
        if not claimed:
            return _Returned(WorkerObservation.SKIPPED)
        return _Returned(WorkerObservation.RETURNED, function())

    try:
        worker = executor.submit(invoke)
    except BaseException as submission:
        try:
            ticket.settle(WorkerObservation.SUBMISSION_FAILED)
        except Exception as settlement:
            submission.add_note(f"Native worker submission retirement failed: {settlement}")
        raise

    # The asyncio notification carries no raw result or exception. Only
    # the actual concurrent Future proves callback exit; cancelling the
    # notification's waiter cannot cancel or fabricate that evidence.
    def notify() -> None:
        if not notification.done():
            notification.set_result(None)

    worker.add_done_callback(lambda _: loop.call_soon_threadsafe(notify))
    cancellation: asyncio.CancelledError | None = None
    cancel_failure: BaseException | None = None

    def signal_cancel(cancelled: asyncio.CancelledError) -> None:
        nonlocal cancellation, cancel_failure
        cancellation = cancelled
        try:
            ticket.cancel()
        except BaseException as failure:
            cancel_failure = failure

    try:
        await asyncio.shield(notification)
    except asyncio.CancelledError as cancelled:
        signal_cancel(cancelled)
        while not worker.done():
            try:
                await asyncio.shield(notification)
            except asyncio.CancelledError:
                continue

    observation, value, failure = _observe(worker)
    # A synchronous handler itself can raise CancelledError. Preserve
    # its original reason just as on the portable compatibility path.
    if cancellation is None and isinstance(failure, asyncio.CancelledError):
        signal_cancel(failure)
    try:
        native_cancelled = ticket.settle(observation)
    except Exception as settlement:
        if cancellation is not None:
            raise cancellation from settlement
        if failure is not None:
            raise failure from settlement
        raise

    if cancellation is not None or native_cancelled or observation is WorkerObservation.EXECUTOR_CANCELLED:
        if failure is not None:
            logger.warning("Synchronous capability %s failed while cancellation was pending:\n%s",
                           name, exception_report(failure))
        elif inspect.iscoroutine(value):
            value.close()
        if cancellation is not None:
            if cancel_failure is not None:
                raise cancellation from cancel_failure
            raise cancellation
        raise asyncio.CancelledError
    if failure is not None:
        raise failure
    if observation is not WorkerObservation.RETURNED:
        raise NativeGateError("worker settlement outcome", GateCode.WRONG_PHASE)
    return value
