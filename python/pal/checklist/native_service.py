"""Typed Portal facade for the passive native checklist owner."""
from __future__ import annotations

from typing import Any, Callable, Mapping, Protocol, cast

import msgpack

from pal.foundation.native_contracts import bind_native_factory
from pal.checklist.service import ChecklistService, ChecklistSnapshot, CheckOutcome


class CursorBinding(Protocol):
    def replace(self, plan: tuple[tuple[str, str], ...]) -> tuple[int, int, Any]: ...
    def mark(self, step: str) -> tuple[int, int, Any]: ...
    def show(self) -> tuple[int, int, Any]: ...
    def clear(self) -> tuple[int, int, Any]: ...


class ChecklistBinding(CursorBinding, Protocol):
    def prepare(self, value: tuple[str, str, bytes]) -> tuple[int, int, Any]: ...
    def install(self, prepared: object) -> tuple[int, int, Any]: ...


class ChecklistModule(Protocol):
    RESIDENT_CHECKLIST_ENABLED: int
    def ResidentChecklist(self, version: int) -> ChecklistBinding: ...


ChecklistFactory = Callable[[int], ChecklistBinding]


def _bind_checklist_factory(module: object) -> ChecklistFactory:
    native = cast(ChecklistModule, module)
    return bind_native_factory(lambda: ((native.RESIDENT_CHECKLIST_ENABLED,), native.ResidentChecklist),
                               (1,), "native resident checklist owner unavailable")


class NativeChecklistCursor(ChecklistService):
    """Generation-local plan. The tool image exports no restore capability."""

    def __init__(self, owner: CursorBinding) -> None:
        self._owner = owner

    @staticmethod
    def _value(receipt: tuple[int, int, Any], plan: tuple[tuple[str, str], ...] = ()) -> Any:
        code, index, value = receipt
        if code == 0:
            return value
        if code == 1:
            raise RuntimeError("native checklist owner thread/interpreter refused")
        if code == 2:
            raise ValueError("checklist plan must contain at least one step")
        if code == 3:
            raise ValueError("checklist plan exceeds 64 steps")
        if code == 4:
            raise ValueError("checklist steps must be non-empty strings")
        if code == 5:
            raise ValueError("checklist step exceeds 1000 chars")
        if code == 6:
            detail = f": {plan[index][0].strip()!r}; use distinct step text" if index < len(plan) else ""
            raise ValueError("duplicate checklist step" + detail)
        if code == 7:
            detail = f": {plan[index][1].strip()!r}" if index < len(plan) else ""
            raise ValueError("invalid checklist status" + detail)
        if code in (8, 9, 10):
            raise ValueError("invalid checklist snapshot payload or schema")
        if code == 11:
            raise RuntimeError("native checklist prepared snapshot already consumed")
        raise RuntimeError(f"unrecognized native checklist receipt: {code}")

    @staticmethod
    def _snapshot(value: Any) -> ChecklistSnapshot | None:
        if value is None:
            return None
        rows, done, markdown, active = value
        plan = tuple({"step": step, "status": status} for step, status in rows)
        return ChecklistSnapshot(plan, done, len(plan), markdown, active)

    def upsert(self, plan: list[dict[str, Any]]) -> ChecklistSnapshot:
        # Preserve the existing facade's input coercion only. All plan
        # validation and publication occur in the native owner.
        proposed = tuple((str(entry.get("step") or ""), str(entry.get("status") or "pending")) for entry in plan)
        value = self._snapshot(self._value(self._owner.replace(proposed), proposed))
        if value is None:
            raise RuntimeError("native checklist replace omitted its snapshot")
        return value

    def check(self, step: str) -> CheckOutcome:
        changed, found, cleared, snapshot = self._value(self._owner.mark(str(step or "")))
        return CheckOutcome(changed=changed, snapshot=self._snapshot(snapshot), found=found, cleared=cleared)

    def show(self) -> ChecklistSnapshot | None:
        return self._snapshot(self._value(self._owner.show()))

    def clear(self) -> bool:
        return bool(self._value(self._owner.clear()))


class NativeChecklistService(NativeChecklistCursor):
    """The sole mutable plan lives in the native owner, never in Python."""

    _owner: ChecklistBinding

    def __init__(self, module: object, *, _factory: ChecklistFactory | None = None) -> None:
        factory = _bind_checklist_factory(module) if _factory is None else _factory
        self._owner = factory(1)

    def prepare_restore_state(self, payload: Mapping[str, Any]) -> Any:
        # The legacy state port already supplies a detached map. Pack the
        # actual schema-1 transport value; C++ performs all validation.
        try:
            packed = msgpack.packb(dict(payload), use_bin_type=True)
        except (TypeError, ValueError, OverflowError) as exc:
            raise ValueError("invalid checklist snapshot payload") from exc
        return self._value(self._owner.prepare(("checklist", "1", packed)))

    def install_restored_items(self, items: Any) -> None:
        self._value(self._owner.install(items))


def native_checklist_factory(module: object) -> Callable[[], NativeChecklistService]:
    """Select the complete owner at composition, not on individual calls."""
    factory = _bind_checklist_factory(module)
    return lambda: NativeChecklistService(module, _factory=factory)
