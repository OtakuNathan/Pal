"""Native registration withdrawal and scope rollback effect continuation."""
from __future__ import annotations

from contextlib import contextmanager
from dataclasses import dataclass
from enum import IntEnum
from typing import Iterator
from pal.core.registration_state import RegistrationPhase
from pal.plugins.native_continuation import ContinuationOwner, ExactContinuation
from pal.shared import RuntimeStatus


class RollbackAction(IntEnum):
    DONE = 0
    PREPARE = 1
    BEGIN_RETIREMENT = 2
    REVOKE = 3
    UNMOUNT = 4
    WITHDRAW_SURFACE = 5
    UNREGISTER = 6
    MARK_WITHDRAWN = 7
    CLOSE_STACK = 8
    DROP_IMPORT = 9
    INSPECT_REGISTRATION = 10
    CLOSE_REGISTRATION = 11


class Result(IntEnum):
    NONE = 0
    COMPLETE = 1
    PROPAGATE = 2


Begin = tuple[int, str, bool, bool]
Payload = tuple[int, str] | tuple[int, int, str] | tuple[str, ...]
Wire = tuple[int, int, int, int, str, int, tuple[int, tuple[str, ...]], str]
ScopeRollbackOwner = ContinuationOwner[Begin, Payload, Wire]
_STATUSES = tuple(RuntimeStatus)
_PHASES = tuple(RegistrationPhase)


def phase_receipt(status: RuntimeStatus, phase: RegistrationPhase, diagnostic: str = "") -> Payload:
    return _STATUSES.index(status), _PHASES.index(phase), diagnostic


@dataclass(frozen=True, slots=True)
class RollbackStep:
    ticket: int
    sequence: int
    action: RollbackAction
    target: str
    status: RuntimeStatus
    result: Result
    errors: tuple[str, ...]
    diagnostic: str


class NativeScopeRollbackCoordinator(ExactContinuation[Begin, Payload, Wire, RollbackStep]):
    def __init__(self, owner: ScopeRollbackOwner) -> None:
        super().__init__(owner, self._checked, "native plugin scope rollback")

    def active(self) -> int:
        return self._owner.active()

    @staticmethod
    def _checked(raw: Wire) -> RollbackStep:
        code, ticket, seq, action, target, status, detail, diagnostic = raw
        if code:
            raise RuntimeError(f"native plugin scope rollback refused (code={code})")
        result, errors = detail
        if (ticket <= 0 or seq <= 0 or not 0 <= action <= 11 or not 0 <= status < len(_STATUSES)
                or not 0 <= result <= 2):
            raise RuntimeError("native plugin scope rollback receipt mismatch")
        if action != RollbackAction.DONE and (not target or status or result or errors or diagnostic):
            raise RuntimeError("native plugin scope rollback pending receipt mismatch")
        if action == RollbackAction.DONE and (target or not result
                or (result == Result.COMPLETE and bool(errors) != (status != 0))
                or (result == Result.PROPAGATE and (not status or errors))):
            raise RuntimeError("native plugin scope rollback terminal receipt mismatch")
        return RollbackStep(ticket, seq, RollbackAction(action), target, _STATUSES[status],
                            Result(result), errors, diagnostic)

    @contextmanager
    def attempt(self, plugin_id: str, scope: bool, candidate: bool) -> Iterator[RollbackStep]:
        with self._attempt(lambda correlation: (correlation, plugin_id, scope, candidate)) as step:
            yield step
