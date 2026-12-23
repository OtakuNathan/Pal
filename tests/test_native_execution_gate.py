"""Actual FF lane receipts, cancellation, worker retirement and native gate lifecycle."""
from __future__ import annotations

import asyncio
import socket
import threading
from types import SimpleNamespace

import pytest

from pal.execution.native_dispatch import native_dispatch_factory
from pal.execution.runtime import ExecutionRuntime
from pal.execution.tool_facade import EmptyToolInput, EmptyToolOutput
from pal.execution.tool_semantics import DIRECT_NONE
from pal.foundation.native_lifecycle_gate import GateCode, NativeGateError, native_lifecycle_gate
from pal.shared.tool_protocol import new_tool_call
from tests.capability_fixture import mount_test_capability
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def gate(native_module):
    if not getattr(native_module, "EXECUTION_GATE_ENABLED", False):
        pytest.skip("gate-enabled native extension required")
    instance = native_lifecycle_gate(native_module, capacity=32)
    try:
        yield instance
    finally:
        instance.close()


async def until(predicate):
    async with asyncio.timeout(3):
        while not predicate():
            await asyncio.sleep(0.001)


def test_native_writer_preference_nested_async_and_no_pool_waiter(gate, monkeypatch):
    def no_pool(*args, **kwargs):
        raise AssertionError("gate acquisition dispatched a Python pool waiter")

    monkeypatch.setattr(asyncio, "to_thread", no_pool)

    async def scenario():
        entered = []

        async def writer():
            async with gate.write_async():
                entered.append("writer")
                async with gate.read_async():
                    assert gate.snapshot().writer

        async def late_reader():
            async with gate.read_async():
                entered.append("reader")

        async with gate.read_async():
            writer_task = asyncio.create_task(writer())
            await until(lambda: gate.snapshot().waiting_writers == 1)
            late = asyncio.create_task(late_reader())
            await until(lambda: gate.snapshot().waiting_readers == 1)
            async with gate.read_async():
                assert gate.snapshot().readers == 1
                assert entered == []
            with pytest.raises(RuntimeError, match="shared lifecycle"):
                async with gate.write_async():
                    pytest.fail("shared lease upgraded")
        await asyncio.gather(writer_task, late)
        assert entered == ["writer", "reader"]
        assert gate.snapshot().readers == 0 and not gate.snapshot().writer

    asyncio.run(asyncio.wait_for(scenario(), 5))


def test_native_child_task_owns_distinct_reader_lease(gate):
    async def scenario():
        entered, release = asyncio.Event(), asyncio.Event()

        async def child():
            async with gate.read_async():
                entered.set()
                await release.wait()

        async with gate.read_async():
            task = asyncio.create_task(child())
            await entered.wait()
            assert gate.snapshot().readers == 2
        assert gate.snapshot().readers == 1
        release.set()
        await task
        assert gate.snapshot().readers == 0

    asyncio.run(asyncio.wait_for(scenario(), 5))


@pytest.mark.parametrize("mode", ["read", "write"])
def test_native_repeated_cancel_preserves_drain_and_original_reason(gate, mode):
    async def scenario():
        async def pending():
            manager = gate.read_async() if mode == "read" else gate.write_async()
            async with manager:
                pytest.fail("cancelled queued call entered")
        with gate.write():
            task = asyncio.create_task(pending())
            await until(lambda: (gate.snapshot().waiting_readers + gate.snapshot().waiting_writers) == 1)
            task.cancel("original cancellation")
            await asyncio.sleep(0)
            task.cancel("repeated cancellation")
            await asyncio.sleep(0)
            assert not task.done()
        with pytest.raises(asyncio.CancelledError) as cancelled:
            await task
        assert cancelled.value.args == ("original cancellation",)
        state = gate.snapshot()
        assert (state.readers, state.writer, state.waiting_readers, state.waiting_writers) == (0, False, 0, 0)
        async with gate.write_async():
            assert gate.snapshot().writer

    asyncio.run(asyncio.wait_for(scenario(), 5))


def test_native_gate_retains_admitted_sync_worker_until_exit(gate, native_module):
    runtime = ExecutionRuntime(lifecycle_gate=gate, dispatch_factory=native_dispatch_factory(native_module))
    entered, finish = threading.Event(), threading.Event()
    ordered = []

    def worker(_):
        entered.set()
        assert finish.wait(5)
        ordered.append("worker_finished")
        return {}

    mount_test_capability(runtime, alias="blocking", canonical_path="op_test_blocking",
        InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, handler=worker, execution=DIRECT_NONE(is_parallel_safe=False))

    async def scenario():
        call = asyncio.create_task(runtime.execute_tool_async(new_tool_call(name="blocking", args={})))
        await until(entered.is_set)
        assert gate.snapshot().readers == 1

        async def writer():
            async with gate.write_async():
                ordered.append("writer_entered")

        retire = asyncio.create_task(writer())
        await until(lambda: gate.snapshot().waiting_writers == 1)
        call.cancel("stop")
        await asyncio.sleep(0)
        call.cancel("again")
        await asyncio.sleep(0)
        assert not retire.done() and gate.snapshot().readers == 1
        finish.set()
        with pytest.raises(asyncio.CancelledError, match="stop"):
            await call
        await retire
        assert ordered == ["worker_finished", "writer_entered"]

    try:
        asyncio.run(asyncio.wait_for(scenario(), 7))
    finally:
        finish.set()
        runtime.shutdown()


def test_native_queued_binding_cannot_adopt_replacement(gate, native_module):
    runtime = ExecutionRuntime(lifecycle_gate=gate, dispatch_factory=native_dispatch_factory(native_module))
    invoked = []
    params = dict(alias="replaceable", canonical_path="op_test_replaceable",
                  InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, execution=DIRECT_NONE(is_parallel_safe=False))
    previous = mount_test_capability(runtime, **params, handler=lambda _: invoked.append("old") or {})

    async def scenario():
        with gate.write():
            queued = asyncio.create_task(runtime.execute_tool_async(new_tool_call(name="replaceable", args={})))
            await until(lambda: gate.snapshot().waiting_readers == 1)
            runtime.unmount_subtree(previous)
            mount_test_capability(runtime, **params, handler=lambda _: invoked.append("new") or {})
        result = await queued
        assert not result.ok and not invoked
        assert (await runtime.execute_tool_async(new_tool_call(name="replaceable", args={}))).ok
        assert invoked == ["new"]

    try:
        asyncio.run(asyncio.wait_for(scenario(), 5))
    finally:
        runtime.shutdown()


def test_native_gate_close_refuses_live_lease(gate):
    with gate.read():
        with pytest.raises(NativeGateError) as error:
            gate.close()
        assert error.value.code is GateCode.BUSY
    gate.close()
    with pytest.raises(NativeGateError) as error:
        gate.snapshot()
    assert error.value.code is GateCode.CLOSED


def test_portal_gate_exact_ticket_and_lost_receiver(native_module, gate):
    raw = native_module.ExecutionGate(1)
    reader, writer = socket.socketpair()
    try:
        status, ticket = raw.submit(1, writer.fileno())
        assert status == 0
        writer.close()
        reader.settimeout(2)
        assert reader.recv(1) == b"\x00"
        assert raw.snapshot()[1] == 1
        assert raw.submit(2, reader.fileno())[0] == GateCode.FULL
        for invalid in (-1, True, 2**64, "1"):
            with pytest.raises((TypeError, RuntimeError, ValueError)):
                raw.release(invalid)
        assert raw.release(ticket) == GateCode.OK
        assert raw.release(ticket) == GateCode.WRONG_TICKET
    finally:
        reader.close()
        writer.close()
        assert raw.close() == GateCode.OK


def test_missing_native_gate_capability_is_explicit():
    with pytest.raises(RuntimeError, match="gate-enabled"):
        native_lifecycle_gate(SimpleNamespace())
