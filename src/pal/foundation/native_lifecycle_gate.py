"""FF-owned lifecycle fence; Python only waits for typed socket receipts."""
from __future__ import annotations

import asyncio
import logging
import weakref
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
    WITHDRAWN = 9
    CONFLICT = 10
    WRONG_MOUNT = 11
    CANCELLED = 12
    WRONG_WORKER = 13


class WorkerObservation(IntEnum):
    RETURNED = 1
    RAISED = 2
    SKIPPED = 3
    EXECUTOR_CANCELLED = 4
    SUBMISSION_FAILED = 5
    CLAIM_FAILED = 6


_TERMINAL_GRANT_REFUSALS = frozenset({
    GateCode.INVALID, GateCode.CLOSED, GateCode.WITHDRAWN, GateCode.WRONG_MOUNT,
})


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
    def prepare_mount(self) -> tuple[int, int]: ...
    def publish_registry(self, update: tuple[int, int, tuple[int, ...]]) -> tuple[int, int]: ...
    def registry_snapshot(self) -> tuple[int, int]: ...
    def admit_mount(self, mount: int) -> int: ...
    def activate_private(self, mount: int) -> int: ...
    def revoke_mount(self, mount: int) -> int: ...
    def submit_bound(self, mode: int, fd: int, mount: int) -> tuple[int, int]: ...
    def prepare_worker(self, parent: int) -> tuple[int, int]: ...
    def claim_worker(self, worker: int) -> int: ...
    def cancel_worker(self, worker: int) -> int: ...
    def settle_worker(self, worker: int, observation: int) -> tuple[int, int, bool]: ...


class NativeGateModule(Protocol):
    EXECUTION_GATE_ENABLED: int
    EXECUTION_REGISTRY_ENABLED: int
    EXECUTION_WORKER_ENABLED: int
    ExecutionGate: Callable[[int | tuple[int, int]], NativeGateBinding]


def _check(operation: str, value: int, *accepted: GateCode) -> GateCode:
    try:
        code = GateCode(value)
    except ValueError as exc:
        raise RuntimeError("unknown native lifecycle gate status") from exc
    if code is not GateCode.OK and code not in accepted:
        raise NativeGateError(operation, code)
    return code


class NativeWorkerTicket:
    """The native owner, not the Python caller, owns the worker phase."""

    __slots__ = ("_owner", "_number")

    def __init__(self, owner: NativeLifecycleGate, number: int) -> None:
        self._owner = owner
        self._number = number

    def claim(self) -> bool:
        return _check("claim worker", self._owner._native.claim_worker(self._number),
                      GateCode.CANCELLED) is GateCode.OK

    def cancel(self) -> None:
        _check("cancel worker", self._owner._native.cancel_worker(self._number))

    def settle(self, observation: WorkerObservation) -> bool:
        code, observed, cancelled = self._owner._native.settle_worker(self._number, int(observation))
        _check("settle worker", code)
        if observed != int(observation):
            raise RuntimeError("native worker settlement receipt mismatch")
        return cancelled


class NativeMountAdmission:
    """Opaque mount identity. No mutable Python liveness bit."""

    __slots__ = ("_owner", "_number", "__weakref__")

    def __init__(self, owner: NativeLifecycleGate, number: int) -> None:
        self._owner = owner
        self._number = number

    @property
    def live(self) -> bool:
        return self._owner.mount_live(self)

    @live.setter
    def live(self, value: bool) -> None:
        if value:
            raise RuntimeError("a native mount cannot be revived by assignment")
        self._owner.revoke_mount(self)


def _retire_private(owner: NativeLifecycleGate, number: int) -> None:
    # There is no published generation retaining a private mount. An old
    # private snapshot keeps its token (and thus its owner) alive until GC.
    try:
        _check("retire private mount", owner._native.revoke_mount(number), GateCode.CLOSED)
    except Exception:
        logging.getLogger(__name__).exception("native private mount cleanup failed")


class NativeLifecycleGate:
    """One native lane for the host fence, not a Python condition or pool waiter.

    The caller owns only a nonrecycled ticket and a receipt socket. Async
    cancellation deliberately retains the existing drain-before-release
    semantics; a cancelled waiting task never enters its handler body.
    """

    def __init__(self, constructor: Callable[[int | tuple[int, int]], NativeGateBinding], capacity: int = 1024, *, registry_enabled: bool = False, worker_enabled: bool = False) -> None:
        self._native = constructor((capacity, capacity)) if worker_enabled else constructor(capacity)
        self._worker_enabled = worker_enabled
        self._registry_enabled = registry_enabled
        _check("initialize", self._native.status())
        self._async_reader: ContextVar[asyncio.Task | None] = ContextVar("native_lifecycle_reader", default=None)
        self._async_writer: ContextVar[asyncio.Task | None] = ContextVar("native_lifecycle_writer", default=None)
        # A child inherits ContextVars but cannot borrow its parent's ticket.
        self._async_ticket: ContextVar[tuple[asyncio.Task | None, int] | None] = ContextVar("native_lifecycle_ticket", default=None)

    @property
    def registry_enabled(self) -> bool:
        return self._registry_enabled

    @property
    def worker_enabled(self) -> bool:
        return self._worker_enabled

    def prepare_worker(self) -> NativeWorkerTicket:
        if not self.worker_enabled:
            raise NativeGateError("prepare worker", GateCode.UNAVAILABLE)
        admission = self._async_ticket.get()
        parent = admission[1] if admission is not None and admission[0] is asyncio.current_task() else 0
        code, number = self._native.prepare_worker(parent)
        _check("prepare worker", code)
        if number <= 0:
            raise RuntimeError("native worker returned an invalid identity")
        return NativeWorkerTicket(self, number)

    def snapshot(self) -> GateSnapshot:
        code, readers, writer, waiting_readers, waiting_writers, lost = self._native.snapshot()
        _check("snapshot", code)
        return GateSnapshot(readers, writer, waiting_readers, waiting_writers, lost)

    @property
    def native_transport(self) -> NativeGateBinding:
        """Typed owner transport for an explicitly negotiated resident port."""
        return self._native

    def close(self) -> None:
        _check("close", self._native.close(), GateCode.CLOSED)

    def _mount_number(self, mount: NativeMountAdmission) -> int:
        if not self.registry_enabled or mount._owner is not self:
            raise NativeGateError("mount owner", GateCode.WRONG_MOUNT)
        return mount._number

    def prepare_mount(self, *, private: bool = False) -> NativeMountAdmission:
        if not self.registry_enabled:
            raise NativeGateError("prepare mount", GateCode.UNAVAILABLE)
        code, number = self._native.prepare_mount()
        _check("prepare mount", code)
        if number <= 0:
            raise RuntimeError("native registry returned an invalid mount identity")
        token = NativeMountAdmission(self, number)
        if private:
            try:
                _check("activate private mount", self._native.activate_private(number))
            except BaseException as error:
                try:
                    self.revoke_mount(token)
                except Exception as cleanup:
                    error.add_note(f"Private mount cleanup failed: {cleanup}")
                raise
            finalizer = weakref.finalize(token, _retire_private, self, number)
            finalizer.atexit = False
        return token

    def publish_registry(self, expected: int, candidate: int, mounts: tuple[NativeMountAdmission, ...]) -> None:
        ids = tuple(self._mount_number(mount) for mount in mounts)
        code, generation = self._native.publish_registry((expected, candidate, ids))
        _check("publish registry", code)
        if generation != candidate:
            raise RuntimeError("native registry publication receipt mismatch")

    def registry_revision(self) -> int:
        code, generation = self._native.registry_snapshot()
        _check("registry revision", code)
        return generation

    def mount_live(self, mount: NativeMountAdmission) -> bool:
        code = _check("admit mount", self._native.admit_mount(self._mount_number(mount)),
                      GateCode.WITHDRAWN, GateCode.CLOSED)
        return code is GateCode.OK

    def revoke_mount(self, mount: NativeMountAdmission) -> None:
        _check("revoke mount", self._native.revoke_mount(self._mount_number(mount)), GateCode.CLOSED)

    def _submit(self, mode: GateMode, mount: NativeMountAdmission | None = None) -> tuple[int, socket.socket]:
        reader, writer = socket.socketpair()
        try:
            code, ticket = (self._native.submit(int(mode), writer.fileno()) if mount is None else
                            self._native.submit_bound(int(mode), writer.fileno(), self._mount_number(mount)))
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

    @staticmethod
    def _terminal_refusal(data: bytes) -> bool:
        # A typed refusal is emitted only after the owner has retired
        # the ticket. Do not send an abandon command after this receipt:
        # a quiescent host could already have closed its ingress.
        return len(data) == 1 and data[0] in _TERMINAL_GRANT_REFUSALS

    def _release(self, ticket: int) -> None:
        _check("release", self._native.release(ticket))

    def _abandon(self, ticket: int) -> None:
        # The owner may have already refused or reclaimed an undeliverable
        # receipt. WRONG_TICKET is terminal for this exact identity.
        _check("abandon", self._native.abandon(ticket), GateCode.WRONG_TICKET)

    def _acquire(self, mode: GateMode, mount: NativeMountAdmission | None = None) -> int:
        ticket, reader = self._submit(mode, mount)
        kept = False
        try:
            data = reader.recv(1)
            kept = self._terminal_refusal(data)
            self._accept(data)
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

    async def _acquire_async(self, mode: GateMode, mount: NativeMountAdmission | None = None) -> int:
        ticket, reader = self._submit(mode, mount)
        kept_or_released = False
        try:
            reader.setblocking(False)
            acquisition = asyncio.create_task(asyncio.get_running_loop().sock_recv(reader, 1))
            try:
                data = await asyncio.shield(acquisition)
            except asyncio.CancelledError as cancelled:
                try:
                    data = await self._drain(acquisition)
                    kept_or_released = self._terminal_refusal(data)
                    self._accept(data)
                    self._release(ticket)
                    kept_or_released = True
                except BaseException as failure:
                    raise cancelled from failure
                raise
            kept_or_released = self._terminal_refusal(data)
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
        ticket_context = self._async_ticket.set((task, ticket)) if self.worker_enabled else None
        try:
            yield
        finally:
            if ticket_context is not None:
                self._async_ticket.reset(ticket_context)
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
        ticket_context = self._async_ticket.set((task, ticket)) if self.worker_enabled else None
        try:
            yield
        finally:
            if ticket_context is not None:
                self._async_ticket.reset(ticket_context)
            self._async_writer.reset(token)
            self._release(ticket)


    @contextmanager
    def binding_sync(self, mode: GateMode | None, mount: NativeMountAdmission):
        if mode is None:
            yield self.mount_live(mount)
            return
        try:
            ticket = self._acquire(mode, mount)
        except NativeGateError as exc:
            if exc.code is not GateCode.WITHDRAWN:
                raise
            yield False
            return
        try:
            yield True
        finally:
            self._release(ticket)

    @asynccontextmanager
    async def binding_async(self, mode: GateMode | None, mount: NativeMountAdmission):
        task = asyncio.current_task()
        if mode is GateMode.EXCLUSIVE and self._async_reader.get() is task:
            raise RuntimeError("A shared lifecycle call cannot acquire exclusive access")
        if (mode is None or self._async_writer.get() is task or
                (mode is GateMode.SHARED and self._async_reader.get() is task)):
            # Reentry already holds a ticket. Its new binding must still
            # be checked, but taking another read could deadlock a writer.
            yield self.mount_live(mount)
            return
        try:
            ticket = await self._acquire_async(mode, mount)
        except NativeGateError as exc:
            if exc.code is not GateCode.WITHDRAWN:
                raise
            yield False
            return
        owner = self._async_reader if mode is GateMode.SHARED else self._async_writer
        token = owner.set(task)
        ticket_context = self._async_ticket.set((task, ticket)) if self.worker_enabled else None
        try:
            yield True
        finally:
            if ticket_context is not None:
                self._async_ticket.reset(ticket_context)
            owner.reset(token)
            self._release(ticket)


def native_lifecycle_gate(module: object, *, capacity: int = 1024, registry: bool = False, workers: bool = False) -> NativeLifecycleGate:
    binding = cast(NativeGateModule, module)
    try:
        enabled = binding.EXECUTION_GATE_ENABLED
        constructor = binding.ExecutionGate
    except AttributeError as exc:
        raise RuntimeError("native lifecycle pilot requires a gate-enabled native extension") from exc
    if enabled != 1 or not callable(constructor):
        raise RuntimeError("native lifecycle pilot requires a gate-enabled native extension")
    if registry:
        try:
            registry_enabled = binding.EXECUTION_REGISTRY_ENABLED
        except AttributeError as exc:
            raise RuntimeError("native registry pilot requires a registry-enabled native extension") from exc
        if registry_enabled != 1:
            raise RuntimeError("native registry pilot requires a registry-enabled native extension")
    if workers:
        if not registry:
            raise RuntimeError("native worker pilot requires the native registry owner")
        try:
            worker_enabled = binding.EXECUTION_WORKER_ENABLED
        except AttributeError as exc:
            raise RuntimeError("native worker pilot requires a worker-enabled native extension") from exc
        if worker_enabled != 1:
            raise RuntimeError("native worker pilot requires a worker-enabled native extension")
    return NativeLifecycleGate(constructor, capacity, registry_enabled=registry, worker_enabled=workers)
