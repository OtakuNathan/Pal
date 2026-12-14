"""Native management transaction; the host only interprets exact effects."""
from __future__ import annotations

from contextlib import contextmanager
from dataclasses import dataclass
from enum import IntEnum
from typing import Iterator
from pal.plugins.native_continuation import ContinuationOwner, ExactContinuation
from pal.shared import RuntimeStatus


class ManagementMode(IntEnum):
    ATTACH = 0
    RELOAD = 1
    ENABLE = 2
    DISABLE = 3


class Source(IntEnum):
    MISSING = 0
    FIRST_PARTY = 1
    THIRD_PARTY = 2


class ManagementAction(IntEnum):
    DONE = 0
    DETACH = 1
    PROBE_GENERATION = 2
    STAGE_ENABLE = 3
    ATTACH = 4
    RESTORE_ENABLE = 5
    COMMIT_ENABLE = 6
    DISABLE_WRITE = 7


class ManagementResult(IntEnum):
    NONE = 0
    REMOVAL_PENDING = 1
    MISSING = 2
    DISABLED = 3
    CLEANUP_PENDING = 4
    PRESERVED = 5
    OPERATION = 6
    DETACH_REFUSED = 7
    ENABLED = 8
    DISABLED_WRITTEN = 9
    RESTORE_FAILED = 10


Facts = tuple[int, bool, bool, bool, bool, bool, bool]
Begin = tuple[int, int, str, Facts]
Payload = bool | tuple[int, str]
Wire = tuple[int, int, int, int, str, int, tuple[int, bool, bool, int], str]
ManagementOwner = ContinuationOwner[Begin, Payload, Wire]
_STATUSES = tuple(RuntimeStatus)


@dataclass(frozen=True, slots=True)
class ManagementStep:
    ticket: int
    sequence: int
    action: ManagementAction
    target: str
    status: RuntimeStatus
    source: Source
    previous_enabled: bool
    previously_disabled: bool
    result: ManagementResult
    diagnostic: str


class NativeManagementCoordinator(ExactContinuation[Begin, Payload, Wire, ManagementStep]):
    def __init__(self, owner: ManagementOwner) -> None:
        super().__init__(owner, self._checked, "native plugin management")

    def active(self) -> int:
        return self._owner.active()

    @staticmethod
    def _checked(raw: Wire) -> ManagementStep:
        code, ticket, seq, action, target, status, detail, diagnostic = raw
        if code:
            raise RuntimeError(f"native plugin management refused (code={code})")
        source, previous_enabled, previously_disabled, result = detail
        if (ticket <= 0 or seq <= 0 or not 0 <= action <= 7 or not 0 <= status < len(_STATUSES)
                or not 0 <= source <= 2 or not 0 <= result <= 10):
            raise RuntimeError("native plugin management receipt mismatch")
        if action != ManagementAction.DONE and (not target or status or result or diagnostic or source == 0):
            raise RuntimeError("native plugin management pending receipt mismatch")
        if action == ManagementAction.DONE and (target or not result):
            raise RuntimeError("native plugin management terminal receipt mismatch")
        return ManagementStep(ticket, seq, ManagementAction(action), target, _STATUSES[status],
                              Source(source), previous_enabled, previously_disabled, ManagementResult(result), diagnostic)

    @contextmanager
    def attempt(self, mode: ManagementMode, plugin_id: str, facts: Facts) -> Iterator[ManagementStep]:
        with self._attempt(lambda correlation: (correlation, int(mode), plugin_id, facts)) as step:
            yield step
