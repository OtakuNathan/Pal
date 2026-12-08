"""Module name/order authority lives in the native roster; handles are DTOs."""
from __future__ import annotations

from enum import IntEnum
from threading import RLock
from typing import Protocol, cast

from pal.core.module_registry import ModuleHandle


class ModuleCode(IntEnum):
    OK = 0
    DUPLICATE = 1
    INVALID = 2
    EXHAUSTED = 3
    FOREIGN_OWNER = 4


Receipt = tuple[int, int, int]
View = tuple[int, tuple[tuple[str, int, int], ...]]


class _Roster(Protocol):
    def claim(self, value: tuple[str, int]) -> Receipt: ...
    def release(self, value: tuple[str, int]) -> Receipt: ...
    def lookup(self, identity: str) -> Receipt: ...
    def read(self) -> View: ...


class _Module(Protocol):
    MODULE_ROSTER_ENABLED: int
    def ModuleRoster(self, version: int) -> _Roster: ...


class NativeModuleRegistry:
    """The resident owns membership; this adapter retains exact handle payloads.

    The Python lock only joins native receipt and opaque Python binding for
    existing cross-thread lifecycle callbacks. It does not protect or decide
    native membership, generation or ordering.
    """

    def __init__(self, module: object) -> None:
        native = cast(_Module, module)
        if getattr(native, "MODULE_ROSTER_ENABLED", 0) != 1 or not callable(getattr(native, "ModuleRoster", None)):
            raise RuntimeError("native module roster contract unavailable")
        self._owner = native.ModuleRoster(1)
        self._payloads: dict[int, ModuleHandle] = {}
        self._next_payload = 1
        self._binding_lock = RLock()

    @staticmethod
    def _check(code: int) -> None:
        if code != ModuleCode.OK:
            raise RuntimeError(f"native module roster refused: {ModuleCode(code).name.lower()}")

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
