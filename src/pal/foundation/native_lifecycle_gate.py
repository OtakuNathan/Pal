"""FF-owned lifecycle fence; Python only waits for typed socket receipts."""
from __future__ import annotations

import asyncio
from contextlib import asynccontextmanager, contextmanager
from contextvars import ContextVar
from dataclasses import dataclass
from enum import IntEnum
import socket
from typing import Callable, Protocol, cast


class GateMode(IntEnum):
    SHARED = 1
    EXCLUSIVE = 2


class GateCode(IntEnum):
    OK = 0
    INVALID = 1
    FULL = 2
    CLOSED = 3
    WRONG_TICKET = 4
    UNAVAILABLE = 5
    WRONG_PHASE = 6
    IO_ERROR = 7
    BUSY = 8


class NativeGateError(RuntimeError):
    def __init__(self, operation: str, code: GateCode) -> None:
        super().__init__(f"native lifecycle gate {operation} refused: {code.name.lower()}")
        self.code = code
        self.operation = operation


@dataclass(frozen=True)
class GateSnapshot:
    readers: int
    writer: bool
    waiting_readers: int
    waiting_writers: int
    lost_receivers: int


class NativeGateBinding(Protocol):
    def status(self) -> int: ...
    def submit(self, mode: int, fd: int) -> tuple[int, int]: ...
    def release(self, ticket: int) -> int: ...
    def abandon(self, ticket: int) -> int: ...
    def snapshot(self) -> tuple[int, int, bool, int, int, int]: ...
    def close(self) -> int: ...


class NativeGateModule(Protocol):
    EXECUTION_GATE_ENABLED: int
    ExecutionGate: Callable[[int], NativeGateBinding]


def _check(operation: str, value: int, *accepted: GateCode) -> GateCode:
    try:
        code = GateCode(value)
    except ValueError as exc:
        raise RuntimeError("unknown native lifecycle gate status") from exc
    if code is not GateCode.OK and code not in accepted:
        raise NativeGateError(operation, code)
    return code


class NativeLifecycleGate:
    """One native lane for the host fence, not a Python condition or pool waiter.

    The caller owns only a nonrecycled ticket and a receipt socket. Async
    cancellation deliberately retains the existing drain-before-release
    semantics; a cancelled waiting task never enters its handler body.
    """

    def __init__(self, constructor: Callable[[int], NativeGateBinding], capacity: int = 1024) -> None:
        self._native = constructor(capacity)
        _check("initialize", self._native.status())
        self._async_reader: ContextVar[asyncio.Task | None] = ContextVar("native_lifecycle_reader", default=None)
        self._async_writer: ContextVar[asyncio.Task | None] = ContextVar("native_lifecycle_writer", default=None)

    def snapshot(self) -> GateSnapshot:
        code, readers, writer, waiting_readers, waiting_writers, lost = self._native.snapshot()
        _check("snapshot", code)
        return GateSnapshot(readers, writer, waiting_readers, waiting_writers, lost)

    def close(self) -> None:
        _check("close", self._native.close(), GateCode.CLOSED)

    def _submit(self, mode: GateMode) -> tuple[int, socket.socket]:
        reader, writer = socket.socketpair()
        try:
            code, ticket = self._native.submit(int(mode), writer.fileno())
            _check("submit", code)
            if ticket <= 0:
                raise RuntimeError("native lifecycle gate returned an invalid ticket")
        except BaseException:
            reader.close()
            raise
        finally:
            writer.close()
        return ticket, reader

    @staticmethod
    def _accept(data: bytes) -> None:
        if len(data) != 1:
            raise NativeGateError("grant receipt", GateCode.IO_ERROR)
        _check("grant", data[0])

    def _release(self, ticket: int) -> None:
        _check("release", self._native.release(ticket))

    def _abandon(self, ticket: int) -> None:
        # The owner may have already refused or reclaimed an undeliverable
        # receipt. WRONG_TICKET is terminal for this exact identity.
        _check("abandon", self._native.abandon(ticket), GateCode.WRONG_TICKET)

    def _acquire(self, mode: GateMode) -> int:
        ticket, reader = self._submit(mode)
        kept = False
        try:
            self._accept(reader.recv(1))
            kept = True
            return ticket
        finally:
            reader.close()
            if not kept:
                self._abandon(ticket)

    @contextmanager
    def read(self):
        ticket = self._acquire(GateMode.SHARED)
        try:
            yield
        finally:
            self._release(ticket)

    @contextmanager
    def write(self):
        ticket = self._acquire(GateMode.EXCLUSIVE)
        try:
            yield
        finally:
            self._release(ticket)

    @staticmethod
    async def _drain(acquisition: asyncio.Task[bytes]) -> bytes:
        while not acquisition.done():
            try:
                await asyncio.shield(acquisition)
            except asyncio.CancelledError:
                continue
        return acquisition.result()

    async def _acquire_async(self, mode: GateMode) -> int:
        ticket, reader = self._submit(mode)
        kept_or_released = False
        try:
            reader.setblocking(False)
            acquisition = asyncio.create_task(asyncio.get_running_loop().sock_recv(reader, 1))
            try:
                data = await asyncio.shield(acquisition)
            except asyncio.CancelledError as cancelled:
                try:
                    self._accept(await self._drain(acquisition))
                    self._release(ticket)
                    kept_or_released = True
                except BaseException as failure:
                    raise cancelled from failure
                raise
            self._accept(data)
            kept_or_released = True
            return ticket
        finally:
            reader.close()
            if not kept_or_released:
                self._abandon(ticket)

    @asynccontextmanager
    async def read_async(self):
        task = asyncio.current_task()
        if self._async_reader.get() is task or self._async_writer.get() is task:
            yield
            return
        ticket = await self._acquire_async(GateMode.SHARED)
        token = self._async_reader.set(task)
        try:
            yield
        finally:
            self._async_reader.reset(token)
            self._release(ticket)

    @asynccontextmanager
    async def write_async(self):
        task = asyncio.current_task()
        if self._async_writer.get() is task:
            yield
            return
        if self._async_reader.get() is task:
            raise RuntimeError("A shared lifecycle call cannot acquire exclusive access")
        ticket = await self._acquire_async(GateMode.EXCLUSIVE)
        token = self._async_writer.set(task)
        try:
            yield
        finally:
            self._async_writer.reset(token)
            self._release(ticket)


def native_lifecycle_gate(module: object, *, capacity: int = 1024) -> NativeLifecycleGate:
    binding = cast(NativeGateModule, module)
    try:
        enabled = binding.EXECUTION_GATE_ENABLED
        constructor = binding.ExecutionGate
    except AttributeError as exc:
        raise RuntimeError("native lifecycle pilot requires a gate-enabled native extension") from exc
    if enabled != 1 or not callable(constructor):
        raise RuntimeError("native lifecycle pilot requires a gate-enabled native extension")
    return NativeLifecycleGate(constructor, capacity)
