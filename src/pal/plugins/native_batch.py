"""Native startup, detach cascade and shutdown continuation receipts."""
from __future__ import annotations

from contextlib import contextmanager
from dataclasses import dataclass
from enum import IntEnum
from typing import Iterator

from pal.plugins.native_continuation import ContinuationOwner, ExactContinuation
from pal.shared import RuntimeStatus


class BatchMode(IntEnum):
    STARTUP = 0
    DETACH = 1
    SHUTDOWN = 2


class BatchAction(IntEnum):
    DONE = 0
    PROBE_ENABLED = 1
    ATTACH = 2
    SUSPEND = 3
    DETACH = 4
    VERIFY_EMPTY = 5


GraphNode = tuple[str, tuple[str, ...], tuple[str, ...], bool]
Begin = tuple[int, int, str, bool, tuple[GraphNode, ...]]
Payload = bool | tuple[int, str] | None
WireStep = tuple[int, int, int, int, str, int, str, str]
BatchOwner = ContinuationOwner[Begin, Payload, WireStep]
_STATUSES = tuple(RuntimeStatus)


@dataclass(frozen=True, slots=True)
class BatchStep:
    ticket: int
    sequence: int
    action: BatchAction
    target: str
    status: RuntimeStatus
    blocked_by: str
    diagnostic: str


def callback_receipt(status: str, detail: str = "") -> tuple[int, str]:
    return _STATUSES.index(RuntimeStatus(status)), detail


class NativeBatchCoordinator(ExactContinuation[Begin, Payload, WireStep, BatchStep]):
    def __init__(self, owner: BatchOwner) -> None:
        super().__init__(owner, self._checked, "native plugin lifecycle batch")

    @staticmethod
    def _checked(raw: WireStep) -> BatchStep:
        code, ticket, seq, action, target, status, blocked, diagnostic = raw
        if code == 5:
            raise ValueError(f"plugin dependency cycle at {diagnostic}")
        if code:
            raise RuntimeError(f"native plugin lifecycle batch refused (code={code})")
        if (ticket < 0 or seq < 0 or bool(ticket) != bool(seq)
                or not 0 <= action <= 5 or not 0 <= status < len(_STATUSES)):
            raise RuntimeError("native plugin lifecycle batch receipt mismatch")
        if action != BatchAction.DONE and (not ticket or status or blocked or diagnostic):
            raise RuntimeError("native plugin lifecycle batch pending receipt mismatch")
        if action == BatchAction.DONE and (target or (not ticket and _STATUSES[status] is not RuntimeStatus.NOT_FOUND)):
            raise RuntimeError("native plugin lifecycle batch terminal receipt mismatch")
        return BatchStep(ticket, seq, BatchAction(action), target, _STATUSES[status], blocked, diagnostic)

    @contextmanager
    def attempt(self, mode: BatchMode, plugin_id: str, exists: bool,
                nodes: tuple[GraphNode, ...]) -> Iterator[BatchStep]:
        with self._attempt(lambda correlation: (correlation, int(mode), plugin_id, exists, nodes)) as step:
            yield step
