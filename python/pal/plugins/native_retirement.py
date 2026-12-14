"""Native generation retirement effects and exact membership receipts."""
from __future__ import annotations

from contextlib import contextmanager
from dataclasses import dataclass
from enum import IntEnum
from typing import Iterator
from pal.plugins.native_continuation import ContinuationOwner, ExactContinuation
from pal.shared import RuntimeStatus


class Member(IntEnum):
    VACANT = 0
    GENERATION = 1
    ROLLBACK = 2


class RetirementAction(IntEnum):
    DONE = 0
    PREFLIGHT = 1
    WITHDRAW = 2
    RESUME = 3
    COMMIT = 4
    MARK_DETACHED = 5
    CLEANUP = 6
    RETAIN_FAILURE = 7
    PUBLISH_ATTACHED_ERROR = 8
    PUBLISH_CLEANUP_FAILED = 9
    FINALIZE = 10


class Result(IntEnum):
    NONE = 0
    OPERATION = 1
    PROPAGATE = 2


Begin = tuple[int, str, int, int, bool, bool]
Payload = tuple[int, str] | tuple[str, ...]
Wire = tuple[int, int, int, int, str, int, tuple[int, int, int, tuple[str, ...]], str]
RetirementOwner = ContinuationOwner[Begin, Payload, Wire]
_STATUSES = tuple(RuntimeStatus)


@dataclass(frozen=True, slots=True)
class RetirementStep:
    ticket: int
    sequence: int
    action: RetirementAction
    target: str
    status: RuntimeStatus
    member: Member
    membership: int
    result: Result
    errors: tuple[str, ...]
    diagnostic: str


class NativeRetirementCoordinator(ExactContinuation[Begin, Payload, Wire, RetirementStep]):
    def __init__(self, owner: RetirementOwner) -> None:
        super().__init__(owner, self._checked, "native plugin retirement")

    def active(self) -> int:
        return self._owner.active()

    @staticmethod
    def _checked(raw: Wire) -> RetirementStep:
        code, ticket, sequence, action, target, status, detail, diagnostic = raw
        if code:
            raise RuntimeError(f"native plugin retirement refused (code={code})")
        member, membership, result, errors = detail
        if (ticket <= 0 or sequence <= 0 or not 0 <= action <= 10 or not 0 <= status < len(_STATUSES)
                or not 0 <= member <= 2 or (member == 0) != (membership == 0)
                or not 0 <= result <= 2):
            raise RuntimeError("native plugin retirement receipt mismatch")
        if action != RetirementAction.DONE and (not target or status or result):
            raise RuntimeError("native plugin retirement pending receipt mismatch")
        if action == RetirementAction.DONE and (target or not result or errors):
            raise RuntimeError("native plugin retirement terminal receipt mismatch")
        if bool(errors) != (action == RetirementAction.RETAIN_FAILURE):
            raise RuntimeError("native plugin retirement failure evidence mismatch")
        return RetirementStep(ticket, sequence, RetirementAction(action), target, _STATUSES[status],
                              Member(member), membership, Result(result), errors, diagnostic)

    @contextmanager
    def attempt(self, plugin_id: str, member: Member, membership: int, record: bool,
                cleanup_started: bool) -> Iterator[RetirementStep]:
        with self._attempt(lambda correlation: (correlation, plugin_id, int(member), membership, record, cleanup_started)) as step:
            yield step
