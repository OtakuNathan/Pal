"""Exact staged plugin publication effect receipts, owned by Native."""
from __future__ import annotations

from contextlib import contextmanager
from dataclasses import dataclass
from enum import IntEnum
from typing import Iterator
from pal.plugins.native_continuation import ContinuationOwner, ExactContinuation
from pal.shared import RuntimeStatus


class PublicationAction(IntEnum):
    DONE = 0
    LOAD = 1
    CREATE_SCOPE = 2
    START_PLUGIN = 3
    REGISTER_MODULE = 4
    CLAIM = 5
    INSTALL_CHANNEL = 6
    INSTALL_EXECUTION = 7
    MARK_PUBLISH = 8
    PROVIDER_REFS = 9
    PROMPT_FRAGMENTS = 10
    EVENT_SOURCES = 11
    EVENT_HANDLERS = 12
    MODULE_CAPABILITIES = 13
    CONTROL_HANDLERS = 14
    DEFER_CONTROL = 15
    BIND_GENERATION = 16
    BIND_HANDLES = 17
    PUBLISH_MODULE = 18
    OBSERVER = 19
    SUBSCRIPTIONS = 20
    SET_ATTACHED = 21
    COMMIT = 22
    ROLLBACK = 23
    RETAIN_ROLLBACK = 24
    RETAIN_GENERATION = 25
    RELEASE_GENERATION = 26
    PUBLISH_FAILURE = 27


class Result(IntEnum):
    NONE = 0
    COMPLETE = 1
    PROPAGATE = 2


class RecordState(IntEnum):
    NONE = 0
    LOAD_FAILED = 1
    CLEANUP_FAILED = 2


Begin = tuple[int, str, str, bool, bool, bool, bool, bool]
Payload = tuple[int, str] | tuple[int, int, str] | tuple[tuple[str, ...], int]
Wire = tuple[int, int, int, int, str, int, tuple[int, int, int, tuple[str, ...]], str]
PublicationOwner = ContinuationOwner[Begin, Payload, Wire]
_STATUSES = tuple(RuntimeStatus)


def bound_receipt(status: RuntimeStatus, membership: int, diagnostic: str = "") -> Payload:
    return _STATUSES.index(status), membership, diagnostic


@dataclass(frozen=True, slots=True)
class PublicationStep:
    ticket: int
    sequence: int
    action: PublicationAction
    target: str
    status: RuntimeStatus
    result: Result
    membership: int
    record_state: RecordState
    errors: tuple[str, ...]
    diagnostic: str


class NativePublicationCoordinator(ExactContinuation[Begin, Payload, Wire, PublicationStep]):
    def __init__(self, owner: PublicationOwner) -> None:
        super().__init__(owner, self._checked, "native plugin publication")
        # Only the language callback payloads are pinned here. Native owns
        # whether their exact attempt can retire.
        self._pins: dict[int, list[object]] = {}

    def pin_effect(self, step: PublicationStep, payload: object) -> None:
        if step.action is PublicationAction.DONE:
            raise RuntimeError("cannot pin a terminal plugin publication")
        self._pins.setdefault(step.ticket, []).append(payload)

    def _close(self, ticket: int) -> None:
        super()._close(ticket)
        self._pins.pop(ticket, None)

    def active(self) -> int:
        return self._owner.active()

    @staticmethod
    def _checked(raw: Wire) -> PublicationStep:
        code, ticket, seq, action, target, status, detail, diagnostic = raw
        if code:
            raise RuntimeError(f"native plugin publication refused (code={code})")
        result, membership, record_state, errors = detail
        if (ticket <= 0 or seq <= 0 or not 0 <= action <= 27 or not 0 <= status < len(_STATUSES)
                or not 0 <= result <= 2 or membership < 0 or not 0 <= record_state <= 2):
            raise RuntimeError("native plugin publication receipt mismatch")
        if action != PublicationAction.DONE:
            if (not target or status or result or bool(errors) != (action == PublicationAction.RETAIN_GENERATION)
                    or bool(record_state) != (action == PublicationAction.PUBLISH_FAILURE)
                    or (diagnostic and action != PublicationAction.PUBLISH_FAILURE)):
                raise RuntimeError("native plugin publication pending receipt mismatch")
        elif (target or not result or errors or record_state
              or (result == Result.PROPAGATE and not status)
              or (result == Result.COMPLETE and diagnostic)):
            raise RuntimeError("native plugin publication terminal receipt mismatch")
        return PublicationStep(ticket, seq, PublicationAction(action), target, _STATUSES[status],
                               Result(result), membership, RecordState(record_state), errors, diagnostic)

    @contextmanager
    def attempt(self, plugin_id: str, module: str, rollback: bool, generation: bool,
                record: bool, manifest: bool, conflict: bool) -> Iterator[PublicationStep]:
        with self._attempt(lambda correlation: (correlation, plugin_id, module, rollback, generation,
                                                 record, manifest, conflict)) as step:
            yield step
