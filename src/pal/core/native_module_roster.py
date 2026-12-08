"""Module name/order authority lives in the native roster; handles are DTOs."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from threading import RLock
from typing import Protocol, cast

from pal.core.module_registry import ModuleHandle
from pal.core.module_background import BUSY_MODULE_WORK, ModuleBackgroundWork


class ModuleCode(IntEnum):
    OK = 0
    DUPLICATE = 1
    INVALID = 2
    EXHAUSTED = 3
    FOREIGN_OWNER = 4
    BUSY = 5


Receipt = tuple[int, int, int]
View = tuple[int, tuple[tuple[str, int, int], ...]]
WorkReceipt = tuple[int, int, int, bool]


class _Roster(Protocol):
    def claim(self, value: tuple[str, int]) -> Receipt: ...
    def release(self, value: tuple[str, int]) -> Receipt: ...
    def lookup(self, identity: str) -> Receipt: ...
    def read(self) -> View: ...
    def background(self, command: tuple[int, int, int]) -> WorkReceipt: ...


class _Module(Protocol):
    MODULE_ROSTER_ENABLED: int
    MODULE_BACKGROUND_GATE_ENABLED: int
    def ModuleRoster(self, version: int) -> _Roster: ...


class WorkAction(IntEnum):
    ACQUIRE = 0
    CLOSE = 1
    RETIRE = 2
    RESUME = 3
    INSPECT = 4


def _check_module_code(code: int) -> None:
    if code == ModuleCode.BUSY:
        raise RuntimeError(BUSY_MODULE_WORK)
    if code != ModuleCode.OK:
        raise RuntimeError(f"native module roster refused: {ModuleCode(code).name.lower()}")


@dataclass(frozen=True)
class NativeModuleBackgroundLease:
    owner: NativeModuleBackgroundWork
    token: int

    def close(self) -> None:
        self.owner._call(WorkAction.CLOSE, self.token)


class NativeModuleBackgroundWork:
    """Only an exact native generation ticket, never a duplicate lease ledger."""

    def __init__(self, owner: _Roster, ticket: int, module_id: str) -> None:
        self._owner = owner
        self._ticket = ticket
        self._module_id = module_id

    def _bound(self) -> bool:
        code, ticket, _ = self._owner.lookup(self._module_id)
        _check_module_code(code)
        return ticket == self._ticket

    def _call(self, action: WorkAction, token: int = 0) -> WorkReceipt:
        receipt = self._owner.background((self._ticket, int(action), token))
        code, issued, active, retired = receipt
        _check_module_code(code)
        if (type(issued) is not int or type(active) is not int or type(retired) is not bool
                or min(issued, active) < 0 or (retired and active)
                or (action is not WorkAction.ACQUIRE and issued)):
            raise RuntimeError("invalid native module work receipt")
        if action is WorkAction.ACQUIRE and ((retired and issued) or (not retired and (not issued or not active))):
            raise RuntimeError("invalid native module work acquisition receipt")
        return receipt

    @property
    def retired(self) -> bool:
        return self._call(WorkAction.INSPECT)[3]

    def acquire(self) -> NativeModuleBackgroundLease | None:
        _, token, _, _ = self._call(WorkAction.ACQUIRE)
        return NativeModuleBackgroundLease(self, token) if token else None

    def check_idle(self) -> None:
        if self._call(WorkAction.INSPECT)[2]:
            raise RuntimeError(BUSY_MODULE_WORK)

    def retire(self) -> None:
        if not self._call(WorkAction.RETIRE)[3]:
            raise RuntimeError("native module work retirement refused")

    def resume(self) -> None:
        # A removed exact generation remains retired; no old ticket can
        # open a replacement's work gate.
        self._call(WorkAction.RESUME)


class NativeModuleRegistry:
    """The resident owns membership; this adapter retains exact handle payloads.

    The Python lock only joins native receipt and opaque Python binding for
    existing cross-thread lifecycle callbacks. It does not protect or decide
    native membership, generation or ordering.
    """

    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        if (getattr(native, "MODULE_ROSTER_ENABLED", 0) != 1
                or getattr(native, "MODULE_BACKGROUND_GATE_ENABLED", 0) != 1
                or not callable(getattr(native, "ModuleRoster", None))):
            raise RuntimeError("native module roster/work gate contract unavailable")
        self._owner = native.ModuleRoster(1)
        if not callable(getattr(self._owner, "background", None)):
            raise RuntimeError("native module work gate contract unavailable")
        self._payloads: dict[int, ModuleHandle] = {}
        self._next_payload = 1
        self._binding_lock = RLock()

    @staticmethod
    def _check(code: int) -> None:
        _check_module_code(code)

    def _resolve(self, ticket: int, payload: int) -> ModuleHandle | None:
        if not ticket and not payload:
            return None
        if not ticket or not payload or payload not in self._payloads:
            raise RuntimeError("native module roster omitted its exact handle binding")
        return self._payloads[payload]

    def register(self, handle: ModuleHandle) -> None:
        with self._binding_lock:
            if self._next_payload >= 2**64:
                raise RuntimeError("native module payload identity exhausted")
            payload = self._next_payload
            self._next_payload += 1
            self._payloads[payload] = handle
            try:
                code, ticket, retired = self._owner.claim((handle.module_id, payload))
            except BaseException as primary:
                # No receipt: reconcile exact ownership before dropping the
                # candidate binding, never leave a published dangling payload.
                try:
                    current_code, current_ticket, current_payload = self._owner.lookup(handle.module_id)
                    self._check(current_code)
                    if current_payload == payload:
                        released = self._owner.release((handle.module_id, current_ticket))
                        if released != (ModuleCode.OK, current_ticket, payload):
                            raise RuntimeError("native module claim cleanup receipt refused")
                    self._payloads.pop(payload)
                except BaseException as cleanup:
                    # Unproven cleanup retains the exact binding and reports
                    # both failures, not an invented success.
                    primary.add_note(f"native module claim cleanup failed: {cleanup}")
                raise
            if code != ModuleCode.OK:
                self._payloads.pop(payload)
                if code == ModuleCode.DUPLICATE:
                    relation = "self" if self._resolve(ticket, retired) is handle else "other"
                    raise ValueError(f"Registration name is already owned ({relation})")
                self._check(code)
            if ticket <= 0 or retired != payload:
                raise RuntimeError("invalid native module claim receipt")
            previous = handle.background_work
            restore_candidate = False
            try:
                if isinstance(previous, NativeModuleBackgroundWork):
                    if previous._bound():
                        raise RuntimeError("module handle still belongs to a live generation")
                    was_retired = False
                elif isinstance(previous, ModuleBackgroundWork):
                    was_retired = previous.freeze_for_adoption()
                    restore_candidate = not was_retired
                else:
                    raise RuntimeError("module candidate has an unknown work gate")
                work = NativeModuleBackgroundWork(self._owner, ticket, handle.module_id)
                # Explicit candidate retirement survives first adoption.
                # Removed native generations never transfer their gate.
                if was_retired:
                    work.retire()
                handle.background_work = work
            except BaseException as primary:
                if restore_candidate:
                    try:
                        previous.resume()
                    except BaseException as cleanup:
                        primary.add_note(f"module candidate gate restoration failed: {cleanup}")
                try:
                    released = self._owner.release((handle.module_id, ticket))
                    if released != (ModuleCode.OK, ticket, payload):
                        raise RuntimeError("native module gate adoption cleanup refused")
                    self._payloads.pop(payload)
                except BaseException as cleanup:
                    primary.add_note(f"native module gate adoption cleanup failed: {cleanup}")
                raise

    def unregister(self, module_id: str, *, expected: ModuleHandle) -> ModuleHandle | None:
        with self._binding_lock:
            code, ticket, payload = self._owner.lookup(module_id)
            self._check(code)
            current = self._resolve(ticket, payload)
            try:
                receipt_code, released_ticket, released_payload = self._owner.release(
                    (module_id, ticket if current is expected else 0))
            except BaseException as primary:
                # A value conversion can fail after the owner released its
                # name. Retain the binding only while that exact ticket is
                # still present, and surface an unproven reconciliation.
                if current is expected:
                    try:
                        actual_code, actual_ticket, actual_payload = self._owner.lookup(module_id)
                        self._check(actual_code)
                        if (actual_ticket, actual_payload) != (ticket, payload):
                            self._payloads.pop(payload)
                    except BaseException as cleanup:
                        primary.add_note(f"native module release reconciliation failed: {cleanup}")
                raise
            self._check(receipt_code)
            if not released_ticket and not released_payload:
                if current is expected:
                    raise RuntimeError("native module roster lost an exact release")
                return None
            if current is not expected or released_ticket != ticket or released_payload != payload:
                raise RuntimeError("native module roster released a foreign generation")
            return self._payloads.pop(released_payload)

    def get(self, module_id: str) -> ModuleHandle | None:
        with self._binding_lock:
            code, ticket, payload = self._owner.lookup(module_id)
            self._check(code)
            return self._resolve(ticket, payload)

    @property
    def modules(self) -> dict[str, ModuleHandle]:
        with self._binding_lock:
            code, rows = self._owner.read()
            self._check(code)
            result: dict[str, ModuleHandle] = {}
            for identity, ticket, payload in rows:
                handle = self._resolve(ticket, payload)
                if handle is None or identity in result:
                    raise RuntimeError("invalid native module roster view")
                result[identity] = handle
            return result

    def is_current(self, handle: ModuleHandle) -> bool:
        return self.get(handle.module_id) is handle and handle.mounted

    def require(self, module_id: str) -> ModuleHandle:
        handle = self.get(module_id)
        if handle is None:
            raise KeyError(f"unknown module: {module_id}")
        return handle
