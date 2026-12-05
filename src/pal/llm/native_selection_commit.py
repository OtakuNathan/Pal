"""Cold I/O effects for the native model-selection commit contract."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from typing import Protocol, cast


class SelectionEffect(IntEnum):
    ACCESS_NOT_APPLICABLE = 0
    ACCESS_NO_CHANGE = 1
    ACCESS_REARMED = 2
    RETIRED = 3
    SETTINGS_COMMITTED = 4
    PUBLISHED = 5
    FAIL = 6


@dataclass(frozen=True, slots=True)
class SelectionReceipt:
    access_rearmed: bool
    transport_retired: bool
    settings_committed: bool
    published: bool


class _CommitPort(Protocol):
    def settle(self, event: int) -> tuple[int, bool, bool, bool, bool]: ...
    def authorize(self, value: tuple[str, str, int]) -> tuple[int, bool, bool, bool, bool]: ...


class _ModulePort(Protocol):
    MODEL_SELECTION_COMMIT_ENABLED: int

    def ModelSelectionCommit(self, value: tuple[str, str, str, str, int]) -> _CommitPort: ...


class NativeSelectionCommit:
    """The native ledger alone orders access, retirement, CAS, and publish."""
    def __init__(self, module: object, source: str | None, target: str, level: str,
                 digest: str, generation: int) -> None:
        port = cast(_ModulePort, module)
        if port.MODEL_SELECTION_COMMIT_ENABLED != 1:
            raise RuntimeError("native model selection commit owner unavailable")
        self._owner = port.ModelSelectionCommit((source or "", target, level, digest, generation))

    @staticmethod
    def _receipt(value: tuple[int, bool, bool, bool, bool]) -> SelectionReceipt:
        code, rearmed, retired, committed, published = value
        if code == 2:
            raise ValueError("Active model or endpoint configuration changed during selection.")
        if code != 0:
            raise RuntimeError(f"native model selection transition refused (code={code})")
        return SelectionReceipt(rearmed, retired, committed, published)

    def settle(self, event: SelectionEffect) -> SelectionReceipt:
        return self._receipt(self._owner.settle(int(event)))

    def access(self, disposition: str | None) -> SelectionReceipt:
        effects = {"not_applicable": SelectionEffect.ACCESS_NOT_APPLICABLE,
                   "no_change": SelectionEffect.ACCESS_NO_CHANGE,
                   "rearmed": SelectionEffect.ACCESS_REARMED}
        if disposition is None or disposition not in effects:
            raise RuntimeError("native model access selection produced no typed receipt")
        return self.settle(effects[disposition])

    def authorize(self, active: str | None, digest: str, generation: int) -> SelectionReceipt:
        return self._receipt(self._owner.authorize((active or "", digest, generation)))
