"""Native worker claim/cancel/settlement with real executor-completion evidence."""
from __future__ import annotations

import asyncio
from concurrent.futures import ThreadPoolExecutor
import logging
import socket
import threading
from types import SimpleNamespace

import pytest

from pal.execution.native_worker import run_native_worker
from pal.foundation.native_lifecycle_gate import GateCode, NativeGateError, NativeWorkerTicket, WorkerObservation, native_lifecycle_gate
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def owner(native_module):
    if not getattr(native_module, "EXECUTION_WORKER_ENABLED", False):
        pytest.skip("worker-enabled native extension required")
    gate = native_lifecycle_gate(native_module, registry=True, workers=True, capacity=16)
    try:
        yield gate
    finally:
        gate.close()


async def until(predicate):
    async with asyncio.timeout(3):
        while not predicate():
            await asyncio.sleep(.001)


def run(owner, executor, function):
    return run_native_worker(owner, executor, function, name="test_worker", logger=logging.getLogger(__name__))


def test_native_worker_pins_exact_parent_until_valid_settlement(native_module, owner):
    raw = native_module.ExecutionGate((2, 1))
    reader, writer = socket.socketpair()
    try:
        code, parent = raw.submit(1, writer.fileno())
        assert code == GateCode.OK
        reader.settimeout(2)
        assert reader.recv(1) == b"\x00"
        code, number = raw.prepare_worker(parent)
        assert code == GateCode.OK
        assert raw.prepare_worker(parent)[0] == GateCode.FULL
        status = raw.release(parent)
        assert status == GateCode.BUSY
        status = raw.claim_worker(number)
        assert status == GateCode.OK
        status = raw.cancel_worker(number)
        assert status == GateCode.OK
        assert raw.settle_worker(number, int(WorkerObservation.SKIPPED))[0] == GateCode.WRONG_PHASE
        status = raw.abandon(parent)
        assert status == GateCode.BUSY
        receipt = raw.settle_worker(number, int(WorkerObservation.RAISED))
        assert receipt == (GateCode.OK, WorkerObservation.RAISED, True)
        assert raw.settle_worker(number, int(WorkerObservation.RAISED))[0] == GateCode.WRONG_WORKER
        status = raw.release(parent)
        assert status == GateCode.OK
    finally:
        reader.close()
        writer.close()
        status = raw.close()
        assert status == GateCode.OK


def test_native_worker_configuration_and_exact_observation(native_module, owner):
    disabled = native_module.ExecutionGate(1)
    assert disabled.prepare_worker(0)[0] == GateCode.UNAVAILABLE
    status = disabled.close()
    assert status == GateCode.OK
    invalid = native_module.ExecutionGate((1, 2))
    status = invalid.status()
    assert status == GateCode.INVALID
    for config in (True, (1, True), (-1, 0), (1, 2**64)):
        with pytest.raises((TypeError, ValueError, RuntimeError)):
            native_module.ExecutionGate(config)
    for obs in (-1, True, 0, 7, 2**64):
        with pytest.raises((TypeError, ValueError, RuntimeError)):
            owner._native.settle_worker(1, obs)


def test_worker_parent_context_cannot_be_borrowed_by_child(owner):
    async def scenario():
        child_ready = asyncio.Event()
        release_child = asyncio.Event()

        async def child():
            # An owner-managed child has no inherited parent ticket.
            ticket = owner.prepare_worker()
            child_ready.set()
            await release_child.wait()
            assert ticket.claim()
            assert not ticket.settle(WorkerObservation.RETURNED)

        async with owner.read_async():
            parent = owner.prepare_worker()
            assert parent.claim()
            ticket = owner._async_ticket.get()[1]
            status = owner._native.release(ticket)
            assert status == GateCode.BUSY
            assert not parent.settle(WorkerObservation.RETURNED)
            task = asyncio.create_task(child())
            await child_ready.wait()
        # If the child pinned the parent's ticket, the context exit above
        # would have failed. The detached reservation still pins host close.
        with pytest.raises(NativeGateError) as error:
            owner.close()
        assert error.value.code is GateCode.BUSY
        release_child.set()
        await task
        assert owner.snapshot().readers == 0

    asyncio.run(asyncio.wait_for(scenario(), 5))


def test_worker_settlement_waits_for_executor_future_not_handler_return(owner, monkeypatch):
    returned = threading.Event()
    complete = threading.Event()
    ordering = []
    with ThreadPoolExecutor(max_workers=1) as pool:
        submit = pool.submit
        def delayed_submit(fn, *args, **kwargs):
            def actual():
                result = fn(*args, **kwargs)
                ordering.append("handler_returned")
                returned.set()
                assert complete.wait(5)
                ordering.append("executor_finished")
                return result
            return submit(actual)
        monkeypatch.setattr(pool, "submit", delayed_submit)

        async def scenario():
            async def execute():
                async with owner.read_async():
                    return await run(owner, pool, lambda: {})
            task = asyncio.create_task(execute())
            try:
                await until(returned.is_set)
                task.cancel("first")
                await asyncio.sleep(0)
                task.cancel("again")
                async def retire():
                    async with owner.write_async():
                        ordering.append("writer")
                writer = asyncio.create_task(retire())
                await until(lambda: owner.snapshot().waiting_writers == 1)
                assert not task.done() and not writer.done()
                assert owner.snapshot().readers == 1
                complete.set()
                with pytest.raises(asyncio.CancelledError) as cancelled:
                    await task
                assert cancelled.value.args == ("first",)
                await writer
                assert ordering == ["handler_returned", "executor_finished", "writer"]
            finally:
                complete.set()

        asyncio.run(asyncio.wait_for(scenario(), 6))


def test_native_submission_refusal_retires_exact_parent(owner):
    pool = ThreadPoolExecutor(max_workers=1)
    pool.shutdown()

    async def scenario():
        async with owner.read_async():
            with pytest.raises(RuntimeError, match="cannot schedule"):
                await run(owner, pool, lambda: pytest.fail("unsubmitted worker ran"))
        async with owner.write_async():
            pass

    asyncio.run(asyncio.wait_for(scenario(), 5))


def test_executor_cancellation_is_unstarted_terminal_evidence(owner):
    occupied, release, submitted = threading.Event(), threading.Event(), threading.Event()
    pool = ThreadPoolExecutor(max_workers=1)
    pool.submit(lambda: occupied.set() or release.wait(5))
    assert occupied.wait(2)
    submit = pool.submit
    def observed(fn, *args, **kwargs):
        result = submit(fn, *args, **kwargs)
        submitted.set()
        return result
    pool.submit = observed

    async def scenario():
        async def execute():
            async with owner.read_async():
                return await run(owner, pool, lambda: pytest.fail("executor cancelled queued callback ran"))
        task = asyncio.create_task(execute())
        await until(submitted.is_set)
        pool.shutdown(wait=False, cancel_futures=True)
        with pytest.raises(asyncio.CancelledError):
            await task
        async with owner.write_async():
            pass

    try:
        asyncio.run(asyncio.wait_for(scenario(), 5))
    finally:
        release.set()
        pool.shutdown(wait=True)


def test_worker_claim_failure_is_not_a_successful_empty_result(owner, monkeypatch):
    def refused(self):
        raise NativeGateError("claim worker", GateCode.FULL)
    monkeypatch.setattr(NativeWorkerTicket, "claim", refused)

    async def scenario():
        with ThreadPoolExecutor(max_workers=1) as pool:
            async with owner.read_async():
                with pytest.raises(RuntimeError, match="claim failed") as failure:
                    await run(owner, pool, lambda: pytest.fail("unclaimed handler ran"))
                assert isinstance(failure.value.__cause__, NativeGateError)
            async with owner.write_async():
                pass

    asyncio.run(asyncio.wait_for(scenario(), 5))


def test_native_worker_preserves_handler_cancelled_error(owner):
    def handler():
        raise asyncio.CancelledError("handler cancellation")

    async def scenario():
        with ThreadPoolExecutor(max_workers=1) as pool:
            async with owner.read_async():
                with pytest.raises(asyncio.CancelledError) as cancelled:
                    await run(owner, pool, handler)
                assert cancelled.value.args == ("handler cancellation",)
            async with owner.write_async():
                pass

    asyncio.run(asyncio.wait_for(scenario(), 5))


def test_cancel_command_failure_retains_actual_drain_and_cause(owner, monkeypatch):
    started, finish = threading.Event(), threading.Event()
    def handler():
        started.set()
        assert finish.wait(5)
        return {}
    def refused(self):
        raise NativeGateError("cancel worker", GateCode.FULL)
    monkeypatch.setattr(NativeWorkerTicket, "cancel", refused)

    async def scenario():
        with ThreadPoolExecutor(max_workers=1) as pool:
            async def execute():
                async with owner.read_async():
                    return await run(owner, pool, handler)
            task = asyncio.create_task(execute())
            try:
                await until(started.is_set)
                task.cancel("original")
                await asyncio.sleep(0)
                assert not task.done() and owner.snapshot().readers == 1
            finally:
                finish.set()
            with pytest.raises(asyncio.CancelledError) as cancelled:
                await task
            assert cancelled.value.args == ("original",)
            assert isinstance(cancelled.value.__cause__, NativeGateError)
            assert cancelled.value.__cause__.code is GateCode.FULL
            async with owner.write_async():
                pass

    asyncio.run(asyncio.wait_for(scenario(), 5))


def test_worker_capability_absence_is_explicit():
    module = SimpleNamespace(EXECUTION_GATE_ENABLED=1, EXECUTION_REGISTRY_ENABLED=1, ExecutionGate=lambda _: None)
    with pytest.raises(RuntimeError, match="worker-enabled"):
        native_lifecycle_gate(module, registry=True, workers=True)
