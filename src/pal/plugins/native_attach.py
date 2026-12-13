"""Exact Native plugin attach continuation, with detached Python effect receipts."""
from __future__ import annotations

from contextlib import contextmanager
from dataclasses import dataclass
from enum import IntEnum
from typing import Iterator

from pal.plugins.native_continuation import ContinuationOwner, ExactContinuation

from pal.shared import RuntimeStatus


class AttachAction(IntEnum):
    DONE = 0
    PROBE_DEPENDENCY = 1
    ATTACH_DEPENDENCY = 2
    BLOCKERS = 3
    ATTACH_SELF = 4
    LIST_RESTORE = 5
    PROBE_RESTORE = 6
    CLEAR_SUSPENSION = 7
    ATTACH_RESTORE = 8


class AttachUpdate(IntEnum):
    NONE = 0
    LOAD_FAILED = 1
    ATTACHED = 2


WireStep = tuple[int, int, int, int, str, int, int, str]
Begin = tuple[int, str, bool, bool, bool, tuple[str, ...]]
Payload = tuple[bool, bool, bool, bool] | tuple[bool, bool] | tuple[int, str] | tuple[str, ...] | bool
Settle = tuple[int, int, int, str, Payload]
_STATUSES = tuple(RuntimeStatus)


AttachOwner = ContinuationOwner[Begin, Payload, WireStep]


@dataclass(frozen=True, slots=True)
class AttachStep:
    ticket: int
    sequence: int
    action: AttachAction
    target: str
    status: RuntimeStatus
    update: AttachUpdate
    diagnostic: str


def callback_receipt(status: str, detail: str = "") -> Payload:
    return _STATUSES.index(RuntimeStatus(status)), detail


class NativeAttachCoordinator(ExactContinuation[Begin, Payload, WireStep, AttachStep]):
    """C++ retains all continuation state. This adapter owns no recursion set."""

    def __init__(self, owner: AttachOwner) -> None:
        super().__init__(owner, self._checked, "native plugin attach")

    @staticmethod
    def _checked(raw: WireStep) -> AttachStep:
        code, ticket, seq, action, target, status, update, diagnostic = raw
        if code:
            raise RuntimeError(f"native plugin attach refused (code={code})")
        if (ticket < 0 or seq < 0 or bool(ticket) != bool(seq)
                or not 0 <= action <= 8 or not 0 <= status < len(_STATUSES)
                or not 0 <= update <= 2):
            raise RuntimeError("native plugin attach receipt mismatch")
        if action != AttachAction.DONE and (not ticket or status or update or diagnostic):
            raise RuntimeError("native plugin attach pending receipt mismatch")
        if action == AttachAction.DONE and (target or (not ticket and _STATUSES[status] not in (RuntimeStatus.ERROR, RuntimeStatus.NOT_FOUND))):
            raise RuntimeError("native plugin attach terminal receipt mismatch")
        return AttachStep(ticket, seq, AttachAction(action), target, _STATUSES[status], AttachUpdate(update), diagnostic)

    @contextmanager
    def attempt(self, plugin_id: str, rollback: bool, removal: bool,
                manifest: bool, dependencies: tuple[str, ...]) -> Iterator[AttachStep]:
        with self._attempt(lambda correlation: (correlation, plugin_id, rollback, removal, manifest, dependencies)) as step:
            yield step
